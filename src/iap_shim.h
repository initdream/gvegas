#ifndef IAP_SHIM_H
#define IAP_SHIM_H

#include <stddef.h>
#include <stdint.h>

int iap_offline_enabled(void);
int iap_glot_redirect_enabled(void);

int iap_fake_getaddrinfo(const char *node, const char *svc, const void *hints_in, void **res_out);
int iap_fake_gethostbyname(const char *name, void **hostent_out);

void iap_record_purchase(const char *sku);
int iap_was_purchased(const char *sku);

void iap_init(void);
void iap_complete_purchase(const char *sku, int success);

const char *iap_products_json(void);

void iap_install_all(uintptr_t base);
void iap_try_inject_items(void);

#endif
