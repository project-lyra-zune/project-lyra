#ifndef TEST_EQ_LIVE_IMAGE_H
#define TEST_EQ_LIVE_IMAGE_H

/* The host tests exercise the request and controller logic without loading an AXF. */
#define EQ_IMAGE_SIZE 1
static const unsigned char embedded_axf[EQ_IMAGE_SIZE] = {0};
static const unsigned char image_digest[32] = {0};

#endif
