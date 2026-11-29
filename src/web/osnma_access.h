/** @file osnma_access.h @brief One-shot access check for the official GSC SFTP service. */
#ifndef NGENE_WEB_OSNMA_ACCESS_H
#define NGENE_WEB_OSNMA_ACCESS_H
#include <stddef.h>

/** Initialize the optional SFTP transport before accepting HTTP requests. */
int NgOsnmaAccessInit(void);
/** Release the transport after HTTP workers have stopped. */
void NgOsnmaAccessShutdown(void);
/** Check access using a trusted SHA256 fingerprint in OpenSSH format.
 * Returns NULL on success or a fixed, non-sensitive error message. */
const char *NgOsnmaAccessCheck(const char *username, const char *password, const char *fingerprint);
/** On success, return a caller-owned tar archive of current GSC products. */
const char *NgOsnmaAccessDownload(const char *username, const char *password,
                                 const char *fingerprint, char **archive, size_t *length);

#endif
