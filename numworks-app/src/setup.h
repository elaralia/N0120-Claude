/* setup.h — sends the settings this app was built with to the bridge. */
#ifndef NWAPP_SETUP_H
#define NWAPP_SETUP_H

/* API key, Wi-Fi networks and certificates from defaults.h and
 * ../stamp-setup.txt. A bridge that keeps count (CLF_SETUP) gets them only when
 * they have changed since the last time; an older one gets defaults.h each
 * time, and only the key while it is on Wi-Fi. */
void setup_push(void);

#endif
