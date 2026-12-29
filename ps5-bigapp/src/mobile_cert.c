#ifdef PLNK_EMBEDDED
#include "mobile_cert.h"
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <mbedtls/oid.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int make_key(mbedtls_pk_context *key,mbedtls_ctr_drbg_context *rng) {
    int rc=mbedtls_pk_setup(key,mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if(!rc)rc=mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1,mbedtls_pk_ec(*key),mbedtls_ctr_drbg_random,rng);
    return rc;
}

static int make_cert(unsigned char *pem,size_t size,mbedtls_pk_context *subject,
                     mbedtls_pk_context *issuer,mbedtls_ctr_drbg_context *rng,
                     const unsigned char ip[4],int root) {
    static const char authority[]="CN=PartyLink Local Pairing";
    mbedtls_x509write_cert cert;
    mbedtls_x509write_crt_init(&cert);
    mbedtls_x509write_crt_set_version(&cert,MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&cert,MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&cert,subject);
    mbedtls_x509write_crt_set_issuer_key(&cert,issuer);
    unsigned char serial[16];
    int rc=mbedtls_ctr_drbg_random(rng,serial,sizeof(serial));
    serial[0]=(serial[0]&0x7f)|1;
    if(!rc)rc=mbedtls_x509write_crt_set_serial_raw(&cert,serial,sizeof(serial));
    if(!rc)rc=mbedtls_x509write_crt_set_subject_name(&cert,root?authority:"CN=PartyLink PS5");
    if(!rc)rc=mbedtls_x509write_crt_set_issuer_name(&cert,authority);
    time_t start=time(NULL),finish;
    if(start<1735689600)rc=-1;
    start-=86400;
    finish=start+(root?365:90)*86400;
    struct tm begin_tm,end_tm;
    char begin[16],end[16];
    if(!rc && (!gmtime_r(&start,&begin_tm) || !gmtime_r(&finish,&end_tm) ||
       strftime(begin,sizeof(begin),"%Y%m%d%H%M%S",&begin_tm)!=14 ||
       strftime(end,sizeof(end),"%Y%m%d%H%M%S",&end_tm)!=14))rc=-1;
    if(!rc)rc=mbedtls_x509write_crt_set_validity(&cert,begin,end);
    if(!rc)rc=mbedtls_x509write_crt_set_basic_constraints(&cert,root,root?0:-1);
    if(!rc)rc=mbedtls_x509write_crt_set_key_usage(&cert,root?
        MBEDTLS_X509_KU_KEY_CERT_SIGN|MBEDTLS_X509_KU_CRL_SIGN:MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    if(!rc && !root) {
        const unsigned char san[]={0x30,0x06,0x87,0x04,ip[0],ip[1],ip[2],ip[3]};
        const unsigned char server_auth[]={0x30,0x0a,0x06,0x08,0x2b,0x06,0x01,0x05,0x05,0x07,0x03,0x01};
        rc=mbedtls_x509write_crt_set_extension(&cert,MBEDTLS_OID_SUBJECT_ALT_NAME,
            MBEDTLS_OID_SIZE(MBEDTLS_OID_SUBJECT_ALT_NAME),0,san,sizeof(san));
        if(!rc)rc=mbedtls_x509write_crt_set_extension(&cert,MBEDTLS_OID_EXTENDED_KEY_USAGE,
            MBEDTLS_OID_SIZE(MBEDTLS_OID_EXTENDED_KEY_USAGE),0,server_auth,sizeof(server_auth));
    }
    if(!rc)rc=mbedtls_x509write_crt_pem(&cert,pem,size,mbedtls_ctr_drbg_random,rng);
    mbedtls_x509write_crt_free(&cert);
    return rc;
}

static int write_all(int fd,const unsigned char *data,size_t size) {
    while(size) {
        ssize_t n=write(fd,data,size);
        if(n<0 && errno==EINTR)continue;
        if(n<=0)return -1;
        size-=(size_t)n;
        data+=n;
    }
    return 0;
}

int plnk_make_local_certificate(plnk_pair_tls *tls,const unsigned char ip[4],const char *path) {
    mbedtls_pk_context authority,server;
    mbedtls_pk_init(&authority);
    mbedtls_pk_init(&server);
    unsigned char ca_pem[2048],leaf_pem[2048],key_pem[2048];
    int rc=make_key(&authority,&tls->random);
    if(!rc)rc=make_key(&server,&tls->random);
    if(!rc)rc=make_cert(ca_pem,sizeof(ca_pem),&authority,&authority,&tls->random,ip,1);
    if(!rc)rc=make_cert(leaf_pem,sizeof(leaf_pem),&server,&authority,&tls->random,ip,0);
    if(!rc)rc=mbedtls_pk_write_key_pem(&server,key_pem,sizeof(key_pem));
    mbedtls_pk_free(&authority); /* the root signing key is never written to disk */
    mbedtls_pk_free(&server);
    if(!rc) {
        char staging[256];
        int n=snprintf(staging,sizeof(staging),"%s.tmp",path);
        if(n<0 || (size_t)n>=sizeof(staging))rc=-1;
        int fd=rc?-1:open(staging,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
        if(fd<0)rc=-1;
        if(!rc && (write_all(fd,key_pem,strlen((char *)key_pem)) ||
                   write_all(fd,leaf_pem,strlen((char *)leaf_pem)) ||
                   write_all(fd,ca_pem,strlen((char *)ca_pem)) || fsync(fd)))rc=-1;
        if(fd>=0 && close(fd))rc=-1;
        if(!rc && rename(staging,path))rc=-1;
        if(rc && fd>=0)(void)unlink(staging);
    }
    mbedtls_platform_zeroize(key_pem,sizeof(key_pem));
    return rc;
}

void plnk_pair_fingerprint(const plnk_pair_tls *tls,char out[65]) {
    out[0]=0;
    const mbedtls_x509_crt *root=tls->cert.next;
    if(!root || !root->raw.p || root->next)return;
    unsigned char digest[32];
    if(mbedtls_sha256(root->raw.p,root->raw.len,digest,0))return;
    static const char digits[]="0123456789ABCDEF";
    for(size_t i=0;i<sizeof(digest);++i){
        out[i*2]=digits[digest[i]>>4];
        out[i*2+1]=digits[digest[i]&15];
    }
    out[64]=0;
}
#endif
