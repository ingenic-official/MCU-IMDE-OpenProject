#include <stdint.h>
#include <string.h>

#include "lib/ring_buffer.h"

static unsigned int ring_buffer_used(const struct ring_buffer_reader *reader)
{
    const struct ring_buffer_writer *writer;
    unsigned int delta;

    if ((reader == NULL) || (reader->writer == NULL)) {
        return 0U;
    }

    writer = reader->writer;
    if (writer->buffer_size == 0U) {
        return 0U;
    }

    delta = writer->n - reader->n;
    return (delta > writer->buffer_size) ? writer->buffer_size : delta;
}

static void ring_buffer_sync_reader(struct ring_buffer_reader *reader,
                                    unsigned int *delta_out)
{
    struct ring_buffer_writer *writer;
    unsigned int delta;

    if ((reader == NULL) || (reader->writer == NULL)) {
        if (delta_out != NULL) {
            *delta_out = 0U;
        }
        return;
    }

    writer = reader->writer;
    if (writer->buffer_size == 0U) {
        if (delta_out != NULL) {
            *delta_out = 0U;
        }
        return;
    }

    delta = writer->n - reader->n;
    if (delta > writer->buffer_size) {
        reader->n += delta - writer->buffer_size;
        delta = writer->buffer_size;
    }

    if (delta_out != NULL) {
        *delta_out = delta;
    }
}

void ring_buffer_writer_init(struct ring_buffer_writer *writer,
                             void *mem,
                             unsigned int mem_size)
{
    if (writer == NULL) {
        return;
    }

    writer->mem = mem;
    writer->buffer_size = mem_size;
    writer->index = 0U;
    writer->n = 0U;
}

void ring_buffer_reader_init(struct ring_buffer_reader *reader,
                             struct ring_buffer_writer *writer)
{
    if (reader == NULL) {
        return;
    }

    reader->writer = writer;
    reader->n = 0U;
}

unsigned int ring_buffer_used_size(struct ring_buffer_reader *reader)
{
    return ring_buffer_used(reader);
}

unsigned int ring_buffer_free_size(struct ring_buffer_reader *reader)
{
    const struct ring_buffer_writer *writer;

    if ((reader == NULL) || (reader->writer == NULL)) {
        return 0U;
    }

    writer = reader->writer;
    return writer->buffer_size - ring_buffer_used(reader);
}

unsigned int ring_buffer_capacity(struct ring_buffer_reader *reader)
{
    if ((reader == NULL) || (reader->writer == NULL)) {
        return 0U;
    }

    return reader->writer->buffer_size;
}

unsigned int ring_buffer_capacity2(struct ring_buffer_writer *writer)
{
    return (writer != NULL) ? writer->buffer_size : 0U;
}

void ring_buffer_add_writer(struct ring_buffer_writer *writer,
                            unsigned int n)
{
    if ((writer == NULL) || (writer->buffer_size == 0U)) {
        return;
    }

    writer->n += n;
    writer->index = (writer->index + (n % writer->buffer_size)) %
                    writer->buffer_size;
}

void ring_buffer_write(struct ring_buffer_writer *writer,
                       const void *src,
                       unsigned int n)
{
    const uint8_t *source;
    uint8_t *memory;
    unsigned int first;

    if ((writer == NULL) || (writer->mem == NULL) ||
        (writer->buffer_size == 0U) || (src == NULL) || (n == 0U)) {
        return;
    }

    source = (const uint8_t *)src;
    memory = (uint8_t *)writer->mem;
    if (n > writer->buffer_size) {
        ring_buffer_add_writer(writer, n - writer->buffer_size);
        source += n - writer->buffer_size;
        n = writer->buffer_size;
    }

    first = writer->buffer_size - writer->index;
    if (n <= first) {
        memcpy(memory + writer->index, source, n);
    } else {
        memcpy(memory + writer->index, source, first);
        memcpy(memory, source + first, n - first);
    }

    ring_buffer_add_writer(writer, n);
}

unsigned int ring_buffer_add_reader(struct ring_buffer_reader *reader,
                                    unsigned int n)
{
    unsigned int delta;

    ring_buffer_sync_reader(reader, &delta);
    if (n > delta) {
        n = delta;
    }
    if (reader != NULL) {
        reader->n += n;
    }

    return n;
}

unsigned int ring_buffer_read(struct ring_buffer_reader *reader,
                              void *dst,
                              unsigned int n)
{
    struct ring_buffer_writer *writer;
    uint8_t *destination;
    uint8_t *memory;
    unsigned int delta;
    unsigned int reader_index;
    unsigned int first;

    if ((reader == NULL) || (reader->writer == NULL) ||
        (reader->writer->mem == NULL) || (dst == NULL) || (n == 0U)) {
        return 0U;
    }

    ring_buffer_sync_reader(reader, &delta);
    if (delta == 0U) {
        return 0U;
    }

    writer = reader->writer;
    if (n > delta) {
        n = delta;
    }

    reader_index = (writer->index + writer->buffer_size - delta) %
                   writer->buffer_size;
    destination = (uint8_t *)dst;
    memory = (uint8_t *)writer->mem;
    first = writer->buffer_size - reader_index;
    if (n <= first) {
        memcpy(destination, memory + reader_index, n);
    } else {
        memcpy(destination, memory + reader_index, first);
        memcpy(destination + first, memory, n - first);
    }

    reader->n += n;
    return n;
}

unsigned int ring_buffer_peek(struct ring_buffer_reader *reader,
                              void *dst,
                              unsigned int n)
{
    struct ring_buffer_writer *writer;
    uint8_t *destination;
    uint8_t *memory;
    unsigned int delta;
    unsigned int reader_index;
    unsigned int first;

    if ((reader == NULL) || (reader->writer == NULL) ||
        (reader->writer->mem == NULL) || (dst == NULL) || (n == 0U)) {
        return 0U;
    }

    ring_buffer_sync_reader(reader, &delta);
    if (delta == 0U) {
        return 0U;
    }

    writer = reader->writer;
    if (n > delta) {
        n = delta;
    }

    reader_index = (writer->index + writer->buffer_size - delta) %
                   writer->buffer_size;
    destination = (uint8_t *)dst;
    memory = (uint8_t *)writer->mem;
    first = writer->buffer_size - reader_index;
    if (n <= first) {
        memcpy(destination, memory + reader_index, n);
    } else {
        memcpy(destination, memory + reader_index, first);
        memcpy(destination + first, memory, n - first);
    }
    return n;
}

unsigned int ring_buffer_get_writer_index(
    struct ring_buffer_writer *writer)
{
    return (writer != NULL) ? writer->index : 0U;
}

unsigned int ring_buffer_get_reader_index(
    struct ring_buffer_reader *reader)
{
    struct ring_buffer_writer *writer;
    unsigned int delta;

    ring_buffer_sync_reader(reader, &delta);
    if ((reader == NULL) || (reader->writer == NULL)) {
        return 0U;
    }

    writer = reader->writer;
    return (writer->index + writer->buffer_size - delta) %
           writer->buffer_size;
}
