// Run the same portrait renderer used by app_main, without ESP-IDF or a panel.
#include <stdio.h>
#include <stdlib.h>
#include "portrait.h"

static uint16_t pixels[PIXELS];

static int save_ppm(const char *path)
{
    FILE *out = fopen(path, "wb");
    if (!out) return 1;
    fprintf(out, "P6\n%d %d\n255\n", SIDE, SIDE);
    for (size_t i = 0; i < PIXELS; ++i) {
        unsigned c = pixels[i];
        fputc((c >> 11) * 255 / 31, out);
        fputc(((c >> 5) & 63) * 255 / 63, out);
        fputc((c & 31) * 255 / 31, out);
    }
    int failed = ferror(out);
    return fclose(out) != 0 || failed;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: preview portrait.ems1 output.ppm\n");
        return 2;
    }
    FILE *file = fopen(argv[1], "rb");
    if (!file) return 1;
    int result = 1;
    uint8_t *data = NULL;
    if (fseek(file, 0, SEEK_END)) goto done;
    long size = ftell(file);
    if (size <= 0) goto done;
    rewind(file);
    data = malloc((size_t)size);
    if (!data || fread(data, 1, size, file) != (size_t)size) goto done;
    if (portrait_open(data, size) != ESP_OK) goto done;
    if (portrait_draw(pixels, 0.033f, 0) != ESP_OK) goto done;
    // At the same animation time the supplied talk level must affect the face.
    static uint16_t rest[PIXELS];
    for (size_t i = 0; i < PIXELS; ++i) rest[i] = pixels[i];
    portrait_close();
    if (portrait_open(data, size) != ESP_OK) goto done;
    if (portrait_draw(pixels, 0.033f, 1) != ESP_OK) goto done;
    size_t changed = 0;
    for (size_t i = 0; i < PIXELS; ++i) changed += rest[i] != pixels[i];
    if (!changed) goto done;
    printf("%zu RGB565 pixels changed with talk level\n", changed);
    result = save_ppm(argv[2]);
done:
    if (result) fprintf(stderr, "Portrait preview failed for %s\n", argv[1]);
    portrait_close();
    free(data);
    fclose(file);
    return result;
}
