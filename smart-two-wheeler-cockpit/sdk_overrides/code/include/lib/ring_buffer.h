#ifndef IM_RING_BUFFER_H
#define IM_RING_BUFFER_H

/**
 * @file ring_buffer.h
 * @brief Non-locking byte ring buffer with one writer and multiple readers.
 *
 * The writer owns the write counter and each reader owns an independent read
 * counter. Data older than the writer's buffer capacity is overwritten; a
 * reader that falls behind is advanced to the oldest data still retained.
 * These helpers do not provide locking or atomic accesses. The caller must
 * serialize concurrent access to the writer and readers as required by the
 * application.
 */

/**
 * @brief Ring buffer write-side state.
 *
 * @note @p mem may be NULL when the caller only uses the counters and index
 *       helpers. Copying data with ring_buffer_write() or ring_buffer_read()
 *       requires valid storage.
 */
struct ring_buffer_writer {
    void *mem;
    unsigned int buffer_size;
    unsigned int index;
    unsigned int n;
};

/**
 * @brief Ring buffer read-side state associated with one reader.
 */
struct ring_buffer_reader {
    unsigned int n;
    struct ring_buffer_writer *writer;
};

/**
 * @brief Initialize a ring buffer writer.
 * @param writer Writer state to initialize; must be non-NULL.
 * @param mem Caller-owned storage, or NULL for counter-only use.
 * @param mem_size Storage capacity in bytes; must be nonzero.
 */
void ring_buffer_writer_init(struct ring_buffer_writer *writer,
                             void *mem,
                             unsigned int mem_size);

/**
 * @brief Initialize one independent reader for a ring buffer writer.
 * @param reader Reader state to initialize; must be non-NULL.
 * @param writer Associated initialized writer; must be non-NULL.
 */
void ring_buffer_reader_init(struct ring_buffer_reader *reader,
                             struct ring_buffer_writer *writer);

/**
 * @brief Return the number of retained bytes not yet consumed by a reader.
 * @param reader Reader state; NULL returns zero.
 * @return Number of readable bytes, capped at the writer capacity.
 */
unsigned int ring_buffer_used_size(struct ring_buffer_reader *reader);

/**
 * @brief Return the free capacity visible to a reader.
 * @param reader Reader state; NULL returns zero.
 * @return Number of bytes available before this reader reaches the writer.
 */
unsigned int ring_buffer_free_size(struct ring_buffer_reader *reader);

/**
 * @brief Return the ring capacity visible to a reader.
 * @param reader Reader state; NULL returns zero.
 */
unsigned int ring_buffer_capacity(struct ring_buffer_reader *reader);

/**
 * @brief Return the ring capacity from the writer side.
 * @param writer Writer state; NULL returns zero.
 */
unsigned int ring_buffer_capacity2(struct ring_buffer_writer *writer);

/**
 * @brief Advance the writer by a number of bytes without copying data.
 * @param writer Writer state; NULL is ignored.
 * @param n Number of bytes to commit.
 */
void ring_buffer_add_writer(struct ring_buffer_writer *writer,
                            unsigned int n);

/**
 * @brief Copy bytes into the ring and commit them to all readers.
 * @param writer Writer state; NULL or zero capacity is ignored.
 * @param src Read-only source bytes; must contain @p n bytes when @p n is nonzero.
 * @param n Number of bytes to write. If larger than the capacity, only the
 *        newest capacity bytes are retained.
 */
void ring_buffer_write(struct ring_buffer_writer *writer,
                       const void *src,
                       unsigned int n);

/**
 * @brief Advance a reader by up to the bytes currently retained.
 * @param reader Reader state; NULL is ignored.
 * @param n Requested number of bytes.
 * @return Number of bytes actually consumed.
 */
unsigned int ring_buffer_add_reader(struct ring_buffer_reader *reader,
                                    unsigned int n);

/**
 * @brief Copy bytes from a reader and advance it.
 * @param reader Reader state; NULL is ignored.
 * @param dst Destination buffer; must contain space for the returned bytes.
 * @param n Maximum number of bytes to read.
 * @return Number of bytes actually copied.
 * @note If the writer storage is NULL, returns zero without advancing the reader.
 */
unsigned int ring_buffer_read(struct ring_buffer_reader *reader,
                              void *dst,
                              unsigned int n);

/**
 * @brief Copy bytes from a reader's current position without advancing it.
 * @param reader Reader state; NULL is ignored.
 * @param dst Destination buffer; must contain space for the returned bytes.
 * @param n Maximum number of bytes to copy.
 * @return Number of bytes actually copied.
 * @note The caller must serialize this reader with ring_buffer_add_reader()
 *       when it later commits the copied bytes.
 */
unsigned int ring_buffer_peek(struct ring_buffer_reader *reader,
                              void *dst,
                              unsigned int n);

/**
 * @brief Return the writer's physical storage index.
 * @param writer Writer state; NULL returns zero.
 */
unsigned int ring_buffer_get_writer_index(
    struct ring_buffer_writer *writer);

/**
 * @brief Return a reader's physical storage index.
 * @param reader Reader state; NULL returns zero.
 * @note A lagging reader is advanced to the oldest retained byte.
 */
unsigned int ring_buffer_get_reader_index(
    struct ring_buffer_reader *reader);

#endif /* IM_RING_BUFFER_H */
