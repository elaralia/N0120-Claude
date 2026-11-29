/* api_client.h — ESP32-only additions to claude_api.h. */
#ifndef ESP32_API_CLIENT_H
#define ESP32_API_CLIENT_H
/* Restore the API key saved by store.c (CONFIG_BRIDGE_PERSIST_SECRETS). */
void claude_api_load_saved_key(void);
#endif
