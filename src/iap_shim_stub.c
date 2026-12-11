#include <stdlib.h>

#include "iap_shim.h"

int iap_offline_enabled(void) {
  return 0;
}

int iap_glot_redirect_enabled(void) {
  const char *e = getenv("GV_GLOT_REDIRECT");
  return e && e[0] && e[0] != '0';
}

int iap_fake_getaddrinfo(const char *node, const char *svc, const void *hints_in, void **res_out) {
  (void)node;
  (void)svc;
  (void)hints_in;
  (void)res_out;
  return 0;
}

int iap_fake_gethostbyname(const char *name, void **hostent_out) {
  (void)name;
  (void)hostent_out;
  return 0;
}

void iap_record_purchase(const char *sku) {
  (void)sku;
}

int iap_was_purchased(const char *sku) {
  (void)sku;
  return 0;
}

void iap_init(void) {}

void iap_complete_purchase(const char *sku, int success) {
  (void)sku;
  (void)success;
}

const char *iap_products_json(void) {
  return "{\"items\":[]}";
}

void iap_install_all(uintptr_t base) {
  (void)base;
}

void iap_try_inject_items(void) {}
