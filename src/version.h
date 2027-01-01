#ifndef VERSION_H
#define VERSION_H

#define PSDM_NAME    "ProsperoDrop PS5"
/* Test builds pass their own label and number (make -f tools/mk/ps5.mk VERSION=... BUILD_NUM=...) */
#ifndef PSDM_VERSION
#define PSDM_VERSION "2.2.9-beta.13"
#endif
#ifndef PSDM_BUILD
#define PSDM_BUILD   198
#endif

/* Isolated from PS5 Download Manager (8130), Dump Forge (8095), OmniPad (8105), HearBridge (8090) and BlueBird (8120) */
#define PSDM_PORT        8135
#define PSDM_STREAM_PORT 8136

#endif /* VERSION_H */
