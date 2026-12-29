#ifdef PLNK_EMBEDDED
#include "mobile_pair.h"
#include "mobile_cert.h"
#include "psn_api.h"
#include <mbedtls/constant_time.h>
#include <mbedtls/platform_util.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef PLNK_PAIR_DIR
#define PLNK_PAIR_DIR "/download0/partylink"
#endif
#define PAIR_CERT PLNK_PAIR_DIR "/pair-cert.pem"
#define PAIR_KEY PLNK_PAIR_DIR "/pair-key.pem"
#define PAIR_PATH "/cuenta/"
static pthread_mutex_t token_lock = PTHREAD_MUTEX_INITIALIZER;
static char token[33];
static uint64_t expires;
static atomic_uint revision;
static atomic_int authorizing;
void plnk_event(const char *, int);

static uint64_t seconds_now(void) {
    struct timespec now = {0};
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (uint64_t)now.tv_sec;
}

static int fill_random(void *unused,unsigned char *out,size_t size,size_t *written) {
    (void)unused;
    *written=0;
    int fd=open("/dev/urandom",O_RDONLY);
    if(fd<0) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    while(*written<size) {
        ssize_t n=read(fd,out+*written,size-*written);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) break;
        *written+=(size_t)n;
    }
    close(fd);
    return *written==size ? 0 : MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
}

void plnk_pair_rotate(void) {
    pthread_mutex_lock(&token_lock);
    const uint64_t now=seconds_now();
    if (!atomic_load(&authorizing) && now && (!token[0] || now>=expires)) {
        const char digits[]="0123456789abcdef";
        unsigned char bytes[16];
        size_t used=0;
        token[0]=0;
        if (!fill_random(NULL,bytes,sizeof(bytes),&used)) {
            for(size_t i=0;i<sizeof(bytes);++i) {
                token[i*2]=digits[bytes[i]>>4];
                token[i*2+1]=digits[bytes[i]&15];
            }
            token[32]=0;
            expires=now+300;
        }
        mbedtls_platform_zeroize(bytes,sizeof(bytes));
        atomic_fetch_add(&revision,1);
    }
    pthread_mutex_unlock(&token_lock);
}

void plnk_pair_reset(void) {
    atomic_store(&authorizing,0);
}

unsigned plnk_pair_revision(void) { return atomic_load(&revision); }

void plnk_pair_address(char *out,size_t cap,const char *origin) {
    pthread_mutex_lock(&token_lock);
    const uint64_t now=seconds_now();
    if (token[0] && now && now<expires)
        snprintf(out,cap,"%s" PAIR_PATH "%s",origin,token);
    else if(cap) out[0]=0;
    pthread_mutex_unlock(&token_lock);
}

static int check_token(const char *candidate,int consume) {
    pthread_mutex_lock(&token_lock);
    const uint64_t now=seconds_now();
    const int valid=token[0] && now && now<expires && strlen(candidate)==32 &&
        !mbedtls_ct_memcmp(candidate,token,32);
    if (valid && consume) {
        atomic_store(&authorizing,1);
        mbedtls_platform_zeroize(token,sizeof(token));
        atomic_fetch_add(&revision,1);
    }
    pthread_mutex_unlock(&token_lock);
    return valid;
}

int plnk_pair_setup(plnk_pair_tls *tls,const unsigned char ip[4]) {
    mbedtls_ssl_config_init(&tls->config);
    mbedtls_ctr_drbg_init(&tls->random);
    mbedtls_entropy_init(&tls->entropy);
    mbedtls_pk_init(&tls->key);
    mbedtls_x509_crt_init(&tls->cert);
    const char *cert_path=PAIR_CERT,*key_path=PAIR_KEY;
    const char *bundle=PLNK_PAIR_DIR "/pair-local.pem";
    struct stat key={0},cert={0};
    const int has_cert=stat(PAIR_CERT,&cert)==0;
    const int has_key=stat(PAIR_KEY,&key)==0;
    if(has_cert!=has_key)return -1;
    const int local=!has_cert;
    if(local) {
        cert_path=key_path=bundle;
#ifndef __FreeBSD__
        if(!getenv("PLNK_TEST_AUTOGEN"))return 1;
#endif
    }
    int rc=mbedtls_entropy_add_source(&tls->entropy,fill_random,NULL,32,MBEDTLS_ENTROPY_SOURCE_STRONG);
    const unsigned char label[]="PartyLink HTTPS pairing";
    if(!rc)rc=mbedtls_ctr_drbg_seed(&tls->random,mbedtls_entropy_func,&tls->entropy,label,sizeof(label)-1);
    if(!rc && local && stat(bundle,&cert)) {
        if(errno!=ENOENT)return -1;
        rc=plnk_make_local_certificate(tls,ip,bundle);
        if(!rc)plnk_event("mobile_tls_created",0);
    }
    if(!rc && (stat(key_path,&key) || stat(cert_path,&cert) || !S_ISREG(key.st_mode) ||
               (key.st_mode&0077) || !S_ISREG(cert.st_mode) || key.st_size<=0 ||
               key.st_size>16384 || cert.st_size<=0 || cert.st_size>32768))return -1;
    if(!rc) rc=mbedtls_x509_crt_parse_file(&tls->cert,cert_path);
    if(!rc) rc=mbedtls_pk_parse_keyfile(&tls->key,key_path,NULL,mbedtls_ctr_drbg_random,&tls->random);
    if(!rc) rc=mbedtls_ssl_config_defaults(&tls->config,MBEDTLS_SSL_IS_SERVER,MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT);
    if(!rc) {
        mbedtls_ssl_conf_rng(&tls->config,mbedtls_ctr_drbg_random,&tls->random);
        mbedtls_ssl_conf_min_tls_version(&tls->config,MBEDTLS_SSL_VERSION_TLS1_2);
        rc=mbedtls_ssl_conf_own_cert(&tls->config,&tls->cert,&tls->key);
    }
    return rc;
}

void plnk_pair_free(plnk_pair_tls *tls) {
    mbedtls_ssl_config_free(&tls->config);
    mbedtls_ctr_drbg_free(&tls->random);
    mbedtls_entropy_free(&tls->entropy);
    mbedtls_pk_free(&tls->key);
    mbedtls_x509_crt_free(&tls->cert);
}

static const char pairing_page[] =
    "<!doctype html><html lang=es><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width, initial-scale=1'>"
    "<title>Vincular PS5 - PartyLink</title>"
    "<style>body{background:#0d1220;color:#e8edf7;font:17px/1.6 system-ui;"
    "max-width:34rem;margin:8vh auto;padding:0 1.4rem}main{background:#171f30;"
    "border:1px solid #303d55;border-radius:20px;padding:1.6rem}"
    "a{color:#b4ceff}input,button{box-sizing:border-box;font:inherit;padding:.65rem;"
    "border:1px solid #52668a;border-radius:8px;color:inherit;background:#253452}"
    "input{width:100%;margin:.5rem 0}button{margin:.25rem .4rem .25rem 0}"
    ".note{font-size:.95rem;color:#c7d4ea}</style>"
    "<main><p>PartyLink</p><h1>Vincular PS5</h1>"
    "<p class=note>Si tu navegador avisa del certificado, <a href='/ca.crt'>descarga la CA de PartyLink</a> "
    "e instalala/confiala en este dispositivo (iPhone: Ajustes &gt; Perfil descargado &gt; Instalar, y activa confianza total en Certificados). "
    "Despues vuelve a abrir esta pagina.</p><ol>"
    "<li><a href='https://account.sonyentertainmentnetwork.com/' target=_blank rel='noopener noreferrer'>"
    "Inicia sesion en PlayStation</a>.</li><li>"
    "<a href='https://ca.account.sony.com/api/v1/ssocookie' target=_blank rel='noopener noreferrer'>"
    "Abre la pagina de NPSSO de Sony</a> y copia el valor de <b>npsso</b>.</li>"
    "<li>Vuelve aqui, pega el valor y pulsa <b>Vincular PS5</b>.</li></ol>"
    "<form method=post autocomplete=off><label for=npsso>NPSSO</label>"
    "<input type=password name=npsso id=npsso autocomplete=off required maxlength=255>"
    "<button id=paste type=button hidden>Pegar</button><button>Vincular PS5</button>"
    "<p id=hint role=status></p></form><script src='/pair.js' defer></script></main></html>";
static const char pair_script[] =
    "'use strict';const p=document.querySelector('#paste'),i=document.querySelector('#npsso');"
    "if(navigator.clipboard&&navigator.clipboard.readText){p.hidden=false;"
    "p.onclick=async()=>{try{i.value=normalize(await navigator.clipboard.readText());}"
    "catch(e){document.querySelector('#hint').textContent='Mantén pulsado el campo y elige Pegar.';}"
    "i.focus();};}"
    "function normalize(text){text=text.trim();try{const obj=JSON.parse(text);"
    "if(typeof obj==='string')return obj.trim();if(obj&&typeof obj.npsso==='string')return obj.npsso.trim();}"
    "catch(e){}return text;}"
    "i.addEventListener('paste',e=>{const text=e.clipboardData?.getData('text');"
    "if(text){e.preventDefault();i.value=normalize(text);}});";

static int tls_send(mbedtls_ssl_context *ssl,const char *data,size_t size) {
    while(size) {
        const int n=mbedtls_ssl_write(ssl,(const unsigned char *)data,size);
        if(n<=0) return -1;
        size-=(size_t)n;
        data+=n;
    }
    return 0;
}
static void reply(mbedtls_ssl_context *ssl,const char *status,const char *type,const char *body) {
    char headers[640];
    const int n=snprintf(headers,sizeof(headers),
        "HTTP/1.1 %s\r\nContent-Type: %s; charset=utf-8\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\nReferrer-Policy: same-origin\r\nConnection: close\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; "
        "base-uri 'none'; frame-ancestors 'none'; form-action 'self'\r\n\r\n",status,type,strlen(body));
    if(n>0 && (size_t)n<sizeof(headers) && !tls_send(ssl,headers,(size_t)n))
        (void)tls_send(ssl,body,strlen(body));
}
static int hex_digit(unsigned char c) {
    if(c>='0'&&c<='9')return c-'0';
    if(c>='A'&&c<='F')return c-'A'+10;
    if(c>='a'&&c<='f')return c-'a'+10;
    return -1;
}
static int decode(const char *body,size_t length,char *out,size_t cap) {
    if(length<6 || memcmp(body,"npsso=",6)) return -1;
    size_t written=0;
    for(size_t i=6;i<length;++i) {
        unsigned char c=(unsigned char)body[i];
        if(c=='%') {
            if(i+2>=length)return -1;
            const int hi=hex_digit((unsigned char)body[++i]),lo=hex_digit((unsigned char)body[++i]);
            if(hi<0 || lo<0)return -1;
            c=(unsigned char)((hi<<4)|lo);
        }
        if(!c || !( (c>='a'&&c<='z') || (c>='A'&&c<='Z') || (c>='0'&&c<='9') ||
                    strchr("._~-+/=",c)) || written+1>=cap) return -1;
        out[written++]=(char)c;
    }
    out[written]=0;
    return written>=16 ? 0 : -1;
}

static char *load_ca_pem(char *out,size_t cap) {
    FILE *f=fopen(PAIR_CERT,"rb");
    if(!f) return NULL;
    char buf[8192]; size_t n=fread(buf,1,sizeof(buf)-1,f); fclose(f);
    if(n==0) return NULL;
    buf[n]=0;
    const char *last=NULL,*p=buf;
    while((p=strstr(p,"-----BEGIN CERTIFICATE-----"))!=NULL){ last=p; ++p; }
    if(!last) return NULL;
    const char *end=strstr(last,"-----END CERTIFICATE-----");
    if(!end) return NULL;
    end+=strlen("-----END CERTIFICATE-----");
    size_t len=(size_t)(end-last);
    if(len+1>cap) return NULL;
    memcpy(out,last,len); out[len]=0;
    return out;
}

static void pair_request(mbedtls_ssl_context *ssl,const char *origin,int linked) {
    char request[5632]={0}, code[256]={0};
    char *end=NULL;
    size_t used=0, size=0;
    const char *status="400 Bad Request",*type="text/plain",*answer="Solicitud de vinculación no válida.";
    for(unsigned i=0;i<16 && used<4096;++i) {
        int n=mbedtls_ssl_read(ssl,(unsigned char *)request+used,4096-used);
        if(n<=0)goto done;
        used+=(size_t)n;
        end=strstr(request,"\r\n\r\n");
        if(end) break;
    }
    if(!end)goto done;
    char *first_end=strstr(request,"\r\n");
    if(!first_end)goto done;
    *first_end=0;
    char method[5],path[64],version[9],rest;
    if(sscanf(request,"%4s %63s %8s %c",method,path,version,&rest)!=3 ||
       strcmp(version,"HTTP/1.1"))goto done;
    const char *actual_host=NULL,*actual_origin=NULL,*referer=NULL,*content_type=NULL;
    int content_length_seen=0;
    const size_t body_at=(size_t)(end+4-request);
    for(char *line=first_end+2;line<end;){
        char *next=strstr(line,"\r\n");
        if(!next || next>end)goto done;
        *next=0;
        char *value=strchr(line,':');
        if(!value)goto done;
        *value++=0;
        while(*value==' ' || *value=='\t')++value;
        if(!strcasecmp(line,"Host")) {
            if(actual_host)goto done;
            actual_host=value;
        } else if(!strcasecmp(line,"Origin")) {
            if(actual_origin)goto done;
            actual_origin=value;
        } else if(!strcasecmp(line,"Referer")) {
            if(referer)goto done;
            referer=value;
        } else if(!strcasecmp(line,"Content-Type")) {
            if(content_type)goto done;
            content_type=value;
        } else if(!strcasecmp(line,"Content-Length")) {
            if(content_length_seen++ || !*value)goto done;
            for(;*value;++value) {
                if(*value<'0'||*value>'9'||size>768)goto done;
                size=size*10+(size_t)(*value-'0');
            }
            if(size>768)goto done;
        } else if(!strcasecmp(line,"Transfer-Encoding"))goto done;
        line=next+2;
    }
    if(!actual_host || strcmp(actual_host,origin+strlen("https://")))goto done;
    if(!strcmp(method,"GET")) {
        if(size)goto done;
        if(!strcmp(path,"/health")){status="200 OK";answer="PartyLink listo\n";}
        else if(!strcmp(path,"/pair.js")){status="200 OK";type="text/javascript";answer=pair_script;}
        else if(!strcmp(path,"/ca.crt") || !strcmp(path,"/ca.pem")) {
            static char ca[4096];
            char *pem=load_ca_pem(ca,sizeof(ca));
            if(pem){status="200 OK";type="application/x-x509-ca-cert";answer=pem;}
            else {status="404 Not Found";answer="Certificado no disponible.";}
        }
        else if(linked && (!strcmp(path,"/cuenta") || !strncmp(path,PAIR_PATH,sizeof(PAIR_PATH)-1))) {
            status="200 OK";answer="Cuenta vinculada. Ya puedes usar PartyLink en tu PS5.";
        } else if(!strncmp(path,PAIR_PATH,sizeof(PAIR_PATH)-1) && check_token(path+sizeof(PAIR_PATH)-1,0)) {
            status="200 OK";type="text/html";answer=pairing_page;
        } else {status="404 Not Found";answer="Escanea el QR que aparece en tu PS5.";}
        goto done;
    }
    if(strcmp(method,"POST") || !content_length_seen || size<6)goto done;
    if(used>body_at+size)goto done;
    for(unsigned i=0;i<8 && used<body_at+size;++i) {
        int n=mbedtls_ssl_read(ssl,(unsigned char *)request+used,body_at+size-used);
        if(n<=0)goto done;
        used+=(size_t)n;
    }
    if(linked) {status="409 Conflict";answer="La cuenta ya está vinculada.";goto done;}
    if(strncmp(path,PAIR_PATH,sizeof(PAIR_PATH)-1) || !check_token(path+sizeof(PAIR_PATH)-1,0)) {
        status="410 Gone";answer="Este QR ha caducado o ya se usó. Escanea el QR actual de tu PS5.";
        goto done;
    }
    // Same-origin keeps Origin on same-origin form navigations while
    // external links still receive no Referer. Some browser versions omit
    // Origin, so accept only their exact same-page Referer as fallback.
    char expected_referer[120];
    snprintf(expected_referer,sizeof(expected_referer),"%s%s",origin,path);
    if(actual_origin ? strcmp(actual_origin,origin) : (!referer || strcmp(referer,expected_referer))) {
        status="403 Forbidden";answer="Vuelve a escanear el QR y envía el código desde esa página.";
        plnk_event("mobile_pair_origin",1);
        goto done;
    }
    if(!content_type || strcasecmp(content_type,"application/x-www-form-urlencoded") ||
       used!=body_at+size || decode(request+body_at,size,code,sizeof(code))) {
        answer="El formato del NPSSO no es válido. Copia el valor que muestra Sony y vuelve a pegarlo.";
        plnk_event("mobile_pair_format",1);
        goto done;
    }
    if(!check_token(path+sizeof(PAIR_PATH)-1,1)){
        status="410 Gone";answer="Este QR ya no está activo. Escanea el QR actual de tu PS5.";
        goto done;
    }
    int login=psn_api_login_npsso(code);
    atomic_store(&authorizing,login?0:2);
    plnk_event("mobile_pair_result",login);
    status=login ? "403 Forbidden" : "200 OK";
    answer=login ? "No se pudo vincular. Comprueba el código y escanea el nuevo QR." :
        "Cuenta vinculada. Ya puedes usar PartyLink en tu PS5.";
done:
    mbedtls_platform_zeroize(code,sizeof(code));
    mbedtls_platform_zeroize(request,sizeof(request));
    reply(ssl,status,type,answer);
}

void plnk_pair_serve(plnk_pair_tls *tls,void *io,mbedtls_ssl_send_t *send_bytes,
                     mbedtls_ssl_recv_t *recv_bytes,const char *origin,int linked) {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_init(&ssl);
    if(!mbedtls_ssl_setup(&ssl,&tls->config)) {
        mbedtls_ssl_set_bio(&ssl,io,send_bytes,recv_bytes,NULL);
        if(!mbedtls_ssl_handshake(&ssl)) {
            pair_request(&ssl,origin,linked);
            (void)mbedtls_ssl_close_notify(&ssl);
        }
    }
    mbedtls_ssl_free(&ssl);
}
#endif
