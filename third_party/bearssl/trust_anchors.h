#ifndef ORBISCAST_BEARSSL_TRUST_ANCHORS_H
#define ORBISCAST_BEARSSL_TRUST_ANCHORS_H

#include <bearssl.h>
#include <stddef.h>

const br_x509_trust_anchor *orbiscast_tls_trust_anchors(size_t *out_num);

#endif
