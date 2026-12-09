#ifndef URL_VALIDATION_H
#define URL_VALIDATION_H

#include <string.h>

/**
 * Validate a Home Assistant URL.
 * Returns true if the URL is valid:
 * - Not empty
 * - Starts with http:// or https://
 * - Length <= 127 (must fit in a 128-byte buffer with null terminator)
 * - No whitespace characters
 */
inline bool validateHaUrl(const char* url) {
  if (!url || url[0] == '\0') {
    return false;
  }

  size_t len = strlen(url);

  // Must fit in config.ha_url (128 bytes including null terminator)
  if (len > 127) {
    return false;
  }

  // Must start with http:// or https://
  if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
    return false;
  }

  // No whitespace allowed
  for (size_t i = 0; i < len; i++) {
    if (url[i] == ' ' || url[i] == '\t' || url[i] == '\n' || url[i] == '\r') {
      return false;
    }
  }

  return true;
}

/**
 * Copy the host part of an http(s) URL into `host`.
 *
 * Handles a port, a path or query, userinfo ("user:pw@") and a bracketed
 * IPv6 literal (returned without the brackets). Returns false if the URL
 * has no http(s) scheme, the host is empty, or it doesn't fit the buffer.
 */
inline bool url_extract_host(const char* url, char* host, size_t host_size) {
  if (!url || !host || host_size == 0) {
    return false;
  }
  const char* start;
  if (strncmp(url, "http://", 7) == 0) {
    start = url + 7;
  } else if (strncmp(url, "https://", 8) == 0) {
    start = url + 8;
  } else {
    return false;
  }

  // The authority ends at the first '/', '?' or '#'.
  size_t authority_len = strcspn(start, "/?#");

  // Skip userinfo: everything up to the last '@' inside the authority.
  for (size_t i = authority_len; i > 0; i--) {
    if (start[i - 1] == '@') {
      start += i;
      authority_len -= i;
      break;
    }
  }

  size_t host_len;
  if (authority_len > 0 && start[0] == '[') {
    // Bracketed IPv6 literal: the host is what's between the brackets.
    const char* close = (const char*)memchr(start, ']', authority_len);
    if (!close) {
      return false;
    }
    start += 1;
    host_len = (size_t)(close - start);
  } else {
    // Otherwise the host ends at the port separator, if any.
    const char* colon = (const char*)memchr(start, ':', authority_len);
    host_len = colon ? (size_t)(colon - start) : authority_len;
  }

  if (host_len == 0 || host_len >= host_size) {
    return false;
  }
  memcpy(host, start, host_len);
  host[host_len] = '\0';
  return true;
}

/**
 * Whether a host is an IP address rather than a name. An IP literal needs no
 * DNS lookup, so it can never be a "name not found" problem.
 */
inline bool host_is_ip_literal(const char* host) {
  if (!host || host[0] == '\0') {
    return false;
  }
  if (strchr(host, ':')) {
    return true;  // Only IPv6 literals contain a colon once the port is gone
  }
  // IPv4: exactly four dot-separated groups of 1-3 digits.
  int groups = 0;
  int digits = 0;
  for (const char* c = host;; c++) {
    if (*c >= '0' && *c <= '9') {
      if (++digits > 3) return false;
    } else if (*c == '.' || *c == '\0') {
      if (digits == 0) return false;
      groups++;
      digits = 0;
      if (*c == '\0') break;
    } else {
      return false;
    }
  }
  return groups == 4;
}

#endif // URL_VALIDATION_H
