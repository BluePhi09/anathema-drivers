/*
 * stubs.c: resource-manager imports from parts a display-only driver on a desktop Turing card never starts.
 *
 * - libspdm_*: the crypto backend of SPDM, used only for confidential computing (Hopper and newer).
 * - nvswitch_os_*: the NVSwitch fabric driver.
 * They answer "no": false, NULL or 0. They are generated from the RM object's import list and carry no prototypes
 * on purpose (each returns 0 in the return register, which is false, NULL, 0 or an ignored value for its caller).
 * The NVLink library helpers, which RM's start-up may reach, are implemented for real.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../mk.h"

#define NO(name) long name(void); long name(void) { return 0; }

NO(libspdm_aead_aes_gcm_decrypt)
NO(libspdm_aead_aes_gcm_decrypt_prealloc)
NO(libspdm_aead_aes_gcm_encrypt)
NO(libspdm_aead_aes_gcm_encrypt_prealloc)
NO(libspdm_aead_free)
NO(libspdm_aead_gcm_prealloc)
NO(libspdm_asn1_get_tag)
NO(libspdm_check_crypto_backend)
NO(libspdm_decode_base64)
NO(libspdm_ec_compute_key)
NO(libspdm_ecdsa_verify)
NO(libspdm_ec_free)
NO(libspdm_ec_generate_key)
NO(libspdm_ec_get_public_key_from_x509)
NO(libspdm_ec_new_by_nid)
NO(libspdm_encode_base64)
NO(libspdm_hkdf_sha256_expand)
NO(libspdm_hkdf_sha256_extract)
NO(libspdm_hkdf_sha384_expand)
NO(libspdm_hkdf_sha384_extract)
NO(libspdm_hmac_sha256_all)
NO(libspdm_hmac_sha256_final)
NO(libspdm_hmac_sha256_free)
NO(libspdm_hmac_sha256_new)
NO(libspdm_hmac_sha256_set_key)
NO(libspdm_hmac_sha256_update)
NO(libspdm_hmac_sha384_all)
NO(libspdm_random_bytes)
NO(libspdm_rsa_free)
NO(libspdm_rsa_get_public_key_from_x509)
NO(libspdm_rsa_new)
NO(libspdm_rsa_pss_sign)
NO(libspdm_rsa_pss_verify)
NO(libspdm_rsa_set_key)
NO(libspdm_sha256_duplicate)
NO(libspdm_sha256_final)
NO(libspdm_sha256_free)
NO(libspdm_sha256_hash_all)
NO(libspdm_sha256_init)
NO(libspdm_sha256_new)
NO(libspdm_sha256_update)
NO(libspdm_sha384_duplicate)
NO(libspdm_sha384_final)
NO(libspdm_sha384_free)
NO(libspdm_sha384_hash_all)
NO(libspdm_sha384_init)
NO(libspdm_sha384_new)
NO(libspdm_sha384_update)
NO(libspdm_x509_compare_date_time)
NO(libspdm_x509_get_cert_from_cert_chain)
NO(libspdm_x509_get_extended_basic_constraints)
NO(libspdm_x509_get_extended_key_usage)
NO(libspdm_x509_get_extension_data)
NO(libspdm_x509_get_issuer_name)
NO(libspdm_x509_get_key_usage)
NO(libspdm_x509_get_serial_number)
NO(libspdm_x509_get_signature_algorithm)
NO(libspdm_x509_get_subject_name)
NO(libspdm_x509_get_validity)
NO(libspdm_x509_get_version)
NO(libspdm_x509_set_date_time)
NO(libspdm_x509_verify_cert)
NO(libspdm_x509_verify_cert_chain)
NO(nvswitch_os_acquire_fabric_mgmt_cap)
NO(nvswitch_os_add_client_event)
NO(nvswitch_os_alloc_contig_memory)
NO(nvswitch_os_assert_log)
NO(nvswitch_os_free)
NO(nvswitch_os_free_contig_memory)
NO(nvswitch_os_get_os_version)
NO(nvswitch_os_get_pid)
NO(nvswitch_os_get_platform_time)
NO(nvswitch_os_get_platform_time_epoch)
NO(nvswitch_os_get_supported_register_events_params)
NO(nvswitch_os_is_admin)
NO(nvswitch_os_is_fabric_manager)
NO(nvswitch_os_is_uuid_in_blacklist)
NO(nvswitch_os_malloc_trace)
NO(nvswitch_os_map_dma_region)
NO(nvswitch_os_memcpy)
NO(nvswitch_os_mem_read32)
NO(nvswitch_os_memset)
NO(nvswitch_os_mem_write32)
NO(nvswitch_os_notify_client_event)
NO(nvswitch_os_override_platform)
NO(nvswitch_os_print)
NO(nvswitch_os_read_registry_dword)
NO(nvswitch_os_remove_client_event)
NO(nvswitch_os_report_error)
NO(nvswitch_os_set_dma_mask)
NO(nvswitch_os_sleep)
NO(nvswitch_os_snprintf)
NO(nvswitch_os_strlen)
NO(nvswitch_os_strncmp)
NO(nvswitch_os_sync_dma_region_for_cpu)
NO(nvswitch_os_sync_dma_region_for_device)
NO(nvswitch_os_unmap_dma_region)
NO(nvswitch_os_vsnprintf)

/* ---- NVLink library helpers -------------------------------------------------------------------------------- */
typedef unsigned long long NvU64;
typedef unsigned long long NvLength;
typedef struct { NvLength size; NvLength pad; } nvl_hdr;
void *nvlink_malloc(NvLength n) { nvl_hdr *h = mk_alloc(sizeof(*h) + n); if (!h) return 0; h->size = n; return h + 1; }
void nvlink_free(void *p) { if (p) { nvl_hdr *h = (nvl_hdr *)p - 1; mk_free(h, sizeof(*h) + h->size); } }
void *nvlink_memset(void *d, int c, NvLength n) { return mk_memset(d, c, n); }
void *nvlink_memcpy(void *d, const void *s, NvLength n) { return mk_memcpy(d, s, n); }
NvLength nvlink_strlen(const char *s) { NvLength n = 0; while (s[n]) n++; return n; }
int nvlink_strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
char *nvlink_strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
void nvlink_sleep(unsigned int ms) { mk_sleep_ms(ms); }
void nvlink_assert(int e) { if (!e) { mk_log("nvlink: assertion failed"); mk_backtrace(); } }
NvU64 nvlink_get_platform_time(void) { return mk_now_ns(); }
int nvlink_is_admin(void) { return 1; }
int nvlink_is_fabric_manager(void *p) { return 0; }
int nvlink_acquire_fabric_mgmt_cap(void *p, NvU64 c) { return -1; }
