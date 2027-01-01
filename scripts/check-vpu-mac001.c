#include "QcomMdt.h"
#include <stdio.h>
#include <stdlib.h>

// liuqin ABL DTB: /reserved-memory/video_region@85700000 (no-map).
#define VIDEO_BASE 0x85700000ull
#define VIDEO_SIZE 0x700000ull

static int read_at(void *file, uint64_t offset, void *out, size_t len)
{
    return fseeko(file, offset, SEEK_SET) || fread(out, 1, len, file) != len;
}

int main(int argc, char **argv)
{
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (!f || fseeko(f, 0, SEEK_END)) return 1;
    off_t size = ftello(f);
    unsigned char elf[20];
    QcomMdtImage image;
    if (size < 52 || read_at(f, 0, elf, sizeof elf) || elf[4] != 1 ||
        elf[18] != 94 || elf[19] || qcom_mdt_parse(&image, size, read_at, f) ||
        !image.relocatable || qcom_mdt_span(&image) > VIDEO_SIZE) return 2;
    uint64_t bytes = qcom_mdt_metadata_size(&image);
    if (!bytes || bytes > 65536) return 3;
    unsigned char *meta = malloc(bytes);
    if (!meta || qcom_mdt_metadata(&image, read_at, f, meta, bytes)) return 4;
    free(meta);
    for (unsigned i = 0; i < image.count; i++) {
        const QcomMdtSegment *s = &image.segment[i];
        if (s->file_offset > (uint64_t)size || s->file_size > size - s->file_offset) return 5;
        uint64_t off;
        if (s->load && qcom_mdt_place(&image, i, VIDEO_BASE, VIDEO_SIZE, &off)) return 6;
    }
    fclose(f);
    printf("Iris2 MDT: %u headers, metadata=%llu span=%llu\n", image.count,
           (unsigned long long)bytes, (unsigned long long)qcom_mdt_span(&image));
    return 0;
}
