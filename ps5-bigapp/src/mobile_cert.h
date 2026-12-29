#pragma once
#include "mobile_pair.h"
int plnk_make_local_certificate(plnk_pair_tls *tls,const unsigned char ip[4],const char *path);
void plnk_pair_fingerprint(const plnk_pair_tls *tls,char out[65]);
