#pragma once
#include <stdint.h>
#include <stdio.h>
#include <zlib.h>
/* Raw-deflate reader on top of the system zlib: sequential, or from a checkpoint (random access into big zip entries). */
typedef struct {
    uint64_t in_pos;      /* file offset of the next whole byte           */
    uint32_t bits, bitval;/* unused bits of the byte before in_pos        */
    uint64_t out_pos;     /* uncompressed position at that point          */
    uint8_t window[32768];/* last 32K of output, oldest first             */
} InfCheckpoint;
typedef struct { z_stream s; int fd, up, end; uint64_t pos, lim; uint8_t buf[131072]; } Inflater;
void inf_open(Inflater *z, int fd, uint64_t start, uint64_t end);
int  inf_resume(Inflater *z, int fd, const InfCheckpoint *cp, uint64_t end);
int  inf_read(Inflater *z, void *dst, uint32_t n);          /* bytes produced (less than n only at the end or after an error) */
void inf_close(Inflater *z);
/* decode everything; cb gets a checkpoint every "span" bytes; returns the decoded size */
uint64_t inf_scan(int fd, uint64_t start, uint64_t end, uint64_t span, int (*cb)(void *ud, const InfCheckpoint *cp, uint64_t out), void *ud);