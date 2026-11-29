/* The label tools\online-instance.ps1 gives a test instance (CFB_INSTANCE), so two windows and logs of one PC can be
 * told apart. Empty for normal play. */
#ifndef CFB_INSTANCE_H
#define CFB_INSTANCE_H

#include <stdlib.h>
#include <string.h>

/* Letters, digits and '-', at most 16 characters, as the script accepts; anything else is no label. */
static inline const char *cfb_instance_label(void) {
    const char *label = getenv("CFB_INSTANCE");
    if (!label || !*label || strlen(label) > 16) return "";
    for (const char *c = label; *c; ++c) {
        const int ok = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-';
        if (!ok) return "";
    }
    return label;
}

#endif
