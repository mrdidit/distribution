// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026-present ROCKNIX (https://github.com/ROCKNIX)

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * This source is built twice as target-native public entry points.  Keeping
 * dispatch native is intentional: FEX may resolve a script's shebang inside
 * its guest rootfs instead of entering the host ROCKNIX environment.
 */
#if defined(ROCKNIX_DISPATCH_CHARGING_MODE) == \
	defined(ROCKNIX_DISPATCH_KPFE_FAST_CHARGE)
#error "Select exactly one charging helper dispatcher"
#endif

#ifndef ROCKNIX_DISPATCH_DT_MODEL_PATH
#define ROCKNIX_DISPATCH_DT_MODEL_PATH \
	"/sys/firmware/devicetree/base/model"
#endif

#ifndef ROCKNIX_DISPATCH_DMI_VENDOR_PATH
#define ROCKNIX_DISPATCH_DMI_VENDOR_PATH "/sys/class/dmi/id/sys_vendor"
#endif

#ifndef ROCKNIX_DISPATCH_DMI_PRODUCT_PATH
#define ROCKNIX_DISPATCH_DMI_PRODUCT_PATH "/sys/class/dmi/id/product_name"
#endif

#ifndef ROCKNIX_DISPATCH_OS_RELEASE_PATH
#define ROCKNIX_DISPATCH_OS_RELEASE_PATH "/etc/os-release"
#endif

#ifndef ROCKNIX_DISPATCH_QUIRKS_ROOT
#define ROCKNIX_DISPATCH_QUIRKS_ROOT "/usr/lib/autostart/quirks"
#endif

#define IDENTITY_SIZE 256
#define IMPLEMENTATION_SIZE 1024

static const char *const environment_variables_to_clear[] = {
	"ROCKNIX_FUNCTIONS",
	"BATTERY",
	"USB",
	"MASTER",
	"SLAVE",
	"COORDINATOR",
	"QUIRK_DEVICE",
	"HW_DEVICE",
	/* Do not let the native dispatcher enter a shell startup hook. */
	"BASH_ENV",
	"ENV",
};

#if defined(ROCKNIX_DISPATCH_CHARGING_MODE)
static const char helper_name[] = "charging_mode";
static const char unsupported_message[] =
	"Charging-mode control is not supported on this device";
#else
static const char helper_name[] = "kpfe_fast_charge";
static const char unsupported_message[] =
	"Experimental KPFE dual-pump charging is not supported on this device";
#endif

enum identity_record_kind {
	IDENTITY_DEVICE_TREE,
	IDENTITY_DMI,
};

static bool read_identity_file(const char *path, char *value, size_t size,
			       enum identity_record_kind kind)
{
	FILE *file;
	unsigned char record[IDENTITY_SIZE + 2];
	size_t length;
	size_t value_length;
	bool valid = false;

	file = fopen(path, "rb");
	if (!file)
		return false;

	length = fread(record, 1, sizeof(record), file);
	if (!ferror(file) && feof(file) && length > 1) {
		value_length = length;
		if (kind == IDENTITY_DEVICE_TREE) {
			if (record[--value_length] != '\0' ||
			    memchr(record, '\0', value_length) != NULL)
				goto out;
		} else {
			if (record[--value_length] != '\n' ||
			    memchr(record, '\0', value_length) != NULL ||
			    memchr(record, '\n', value_length) != NULL)
				goto out;
			if (value_length > 0 && record[value_length - 1] == '\r')
				value_length--;
			if (memchr(record, '\r', value_length) != NULL)
				goto out;
		}

		if (value_length > 0 && value_length < size) {
			memcpy(value, record, value_length);
			value[value_length] = '\0';
			valid = true;
		}
	}

out:
	if (fclose(file) != 0)
		return false;
	return valid;
}

/* Match the existing profile's unquoted echo and slash replacement. */
static bool normalise_device_identity(char *value)
{
	char *read = value;
	char *write = value;
	bool pending_space = false;

	while (*read && isspace((unsigned char)*read))
		read++;

	for (; *read; read++) {
		unsigned char character = (unsigned char)*read;

		if (isspace(character)) {
			pending_space = write != value;
			continue;
		}
		if (iscntrl(character))
			return false;
		if (pending_space) {
			*write++ = ' ';
			pending_space = false;
		}
		*write++ = character == '/' ? '-' : (char)character;
	}
	*write = '\0';

	return write != value && strcmp(value, ".") != 0 &&
		strcmp(value, "..") != 0;
}

static bool get_device_identity(char *identity, size_t size)
{
	struct stat status;
	char vendor[IDENTITY_SIZE];
	char product[IDENTITY_SIZE];
	int written;

	if (stat(ROCKNIX_DISPATCH_DT_MODEL_PATH, &status) == 0) {
		return read_identity_file(ROCKNIX_DISPATCH_DT_MODEL_PATH,
					  identity, size,
					  IDENTITY_DEVICE_TREE) &&
			normalise_device_identity(identity);
	}
	if (errno != ENOENT && errno != ENOTDIR)
		return false;

	if (!read_identity_file(ROCKNIX_DISPATCH_DMI_VENDOR_PATH, vendor,
					sizeof(vendor), IDENTITY_DMI) ||
	    !read_identity_file(ROCKNIX_DISPATCH_DMI_PRODUCT_PATH, product,
					sizeof(product), IDENTITY_DMI))
		return false;

	written = snprintf(identity, size, "%s %s", vendor, product);
	if (written < 0 || (size_t)written >= size)
		return false;

	return normalise_device_identity(identity);
}

#if defined(ROCKNIX_DISPATCH_CHARGING_MODE)
static char *trim_ascii_space(char *value)
{
	char *end;

	while (*value && isspace((unsigned char)*value))
		value++;
	end = value + strlen(value);
	while (end > value && isspace((unsigned char)end[-1]))
		end--;
	*end = '\0';

	return value;
}

static bool safe_platform_identity(const char *value)
{
	const unsigned char *cursor = (const unsigned char *)value;

	if (!*cursor || strcmp(value, ".") == 0 || strcmp(value, "..") == 0)
		return false;
	for (; *cursor; cursor++) {
		if (!((*cursor >= 'A' && *cursor <= 'Z') ||
		      (*cursor >= 'a' && *cursor <= 'z') ||
		      (*cursor >= '0' && *cursor <= '9') ||
		      *cursor == '_' || *cursor == '-' || *cursor == '.'))
			return false;
	}

	return true;
}

static bool parse_platform_identity(char *value, char *identity, size_t size)
{
	char quote = '\0';
	char *cursor;
	size_t length;
	int written;

	value = trim_ascii_space(value);
	length = strlen(value);
	if (length == 0)
		return false;

	if (value[0] == '"' || value[0] == '\'') {
		quote = value[0];
		if (length < 2 || value[length - 1] != quote)
			return false;
		value[length - 1] = '\0';
		value++;
	} else {
		for (cursor = value; *cursor; cursor++) {
			if (isspace((unsigned char)*cursor) || *cursor == '"' ||
			    *cursor == '\'')
				return false;
		}
	}

	for (cursor = value; *cursor; cursor++) {
		if (*cursor == '\\' || (quote && *cursor == quote))
			return false;
	}
	if (!safe_platform_identity(value))
		return false;

	written = snprintf(identity, size, "%s", value);
	return written >= 0 && (size_t)written < size;
}

static bool get_platform_identity(char *identity, size_t size)
{
	FILE *file;
	char *line = NULL;
	size_t allocated = 0;
	bool found = false;
	bool valid = false;

	file = fopen(ROCKNIX_DISPATCH_OS_RELEASE_PATH, "r");
	if (!file)
		return false;

	while (true) {
		ssize_t line_length = getline(&line, &allocated, file);

		if (line_length < 0)
			break;
		if (memchr(line, '\0', (size_t)line_length) != NULL) {
			valid = false;
			break;
		}
		if (strncmp(line, "HW_DEVICE=", 10) != 0)
			continue;
		if (found) {
			valid = false;
			break;
		}
		found = true;
		valid = parse_platform_identity(line + 10, identity, size);
		if (!valid)
			break;
	}

	if (ferror(file))
		valid = false;
	free(line);
	if (fclose(file) != 0)
		return false;
	return found && valid;
}
#endif

static bool regular_file(const char *path)
{
	struct stat status;

	return stat(path, &status) == 0 && S_ISREG(status.st_mode);
}

static bool implementation_path(char *path, size_t size, const char *kind,
				const char *identity)
{
	int written;

	written = snprintf(path, size, "%s/%s/%s/bin/%s",
			   ROCKNIX_DISPATCH_QUIRKS_ROOT, kind, identity,
			   helper_name);
	return written >= 0 && (size_t)written < size;
}

static bool clear_override_environment(void)
{
	size_t index;

	for (index = 0;
	     index < sizeof(environment_variables_to_clear) /
		     sizeof(environment_variables_to_clear[0]);
	     index++) {
		if (unsetenv(environment_variables_to_clear[index]) != 0) {
			fprintf(stderr, "%s: failed to clear %s: %s\n",
				helper_name, environment_variables_to_clear[index],
				strerror(errno));
			return false;
		}
	}

	return true;
}

int main(int argc, char **argv)
{
	char identity[IDENTITY_SIZE];
	char implementation[IMPLEMENTATION_SIZE];
	bool selected = false;

	if (argc < 1 || !argv || !argv[0])
		return 2;
	if (!clear_override_environment())
		return 1;

	if (get_device_identity(identity, sizeof(identity)) &&
	    implementation_path(implementation, sizeof(implementation),
				"devices", identity) &&
	    regular_file(implementation))
		selected = true;

#if defined(ROCKNIX_DISPATCH_CHARGING_MODE)
	if (!selected && get_platform_identity(identity, sizeof(identity)) &&
	    implementation_path(implementation, sizeof(implementation),
				"platforms", identity) &&
	    regular_file(implementation))
		selected = true;
#endif

	if (!selected) {
		fprintf(stderr, "%s\n", unsupported_message);
		return 1;
	}

	/* Match shell exec: private argv[0], untouched public arguments. */
	argv[0] = implementation;
	execv(implementation, argv);
	fprintf(stderr, "%s: %s\n", implementation, strerror(errno));
	return 126;
}
