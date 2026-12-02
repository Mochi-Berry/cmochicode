#ifndef CMC_AOT_H
#define CMC_AOT_H

#include "cmochi.h"

typedef struct {
    unsigned char *data;
    size_t len;
} CmcMbc;

typedef struct {
    char fingerprint[17];
    char *mbcc;
    CmcMbc mbc;
} CmcAotBundle;

void cmc_aot_fingerprint(const char *data, size_t len, char out[17]);
char *cmc_aot_mbcc(const char *generated_c, const char *source,
                   size_t source_len, const char *source_name,
                   const char *target);
CmcAotBundle cmc_aot_bundle(CmcCtx *ctx, CmcNode *program,
                            const char *generated_c, const char *source,
                            size_t source_len, const char *source_name,
                            const char *target);
void cmc_aot_bundle_free(CmcAotBundle *b);
char *cmc_mbc_decompile(const unsigned char *data, size_t len);
int cmc_mbc_write(const char *path, const CmcMbc *mbc);
int cmc_mbc_read(const char *path, CmcMbc *out);
void cmc_mbc_free(CmcMbc *mbc);

#endif
