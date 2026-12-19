// bs_mir_bitstream.h: low-level LLVM bitstream writer for Blacksmith's MIR emitter.
#ifndef BS_MIR_BITSTREAM_H
#define BS_MIR_BITSTREAM_H

#include <stddef.h>
#include "bs_bellows_mem_cpp.hpp"
#include <stdint.h>
namespace bs::mir {

class BitstreamWriter {
 public:
  BitstreamWriter();

  void write_bytes_raw(const uint8_t *data, size_t len);
  void write_bits(uint64_t val, uint32_t width);
  void write_vbr(uint64_t val, uint32_t width);
  void align32();
  // Appends every bit `other` holds, wherever this writer's cursor is (DMX-0580: a block rendered apart).
  void append(const BitstreamWriter &other);

  // Enters a subblock and returns the byte offset of its 32-bit word-count placeholder.
  size_t enter_block(uint32_t block_id, uint32_t outer_abbrev_w, uint32_t inner_abbrev_w);
  void exit_block(size_t len_pos, uint32_t inner_abbrev_w);

  void emit_record(uint32_t abbrev_w, uint32_t code, const uint64_t *ops, size_t count);
  void emit_record(uint32_t abbrev_w, uint32_t code, std::initializer_list<uint64_t> ops);
  void emit_record_str(uint32_t abbrev_w, uint32_t code, bs_mem::StrView text);

  // Defines a local abbreviation [LIT(lit_code), BLOB] (first local abbrev gets id 4).
  void define_blob_abbrev(uint32_t abbrev_w, uint32_t lit_code);
  void emit_blob_abbrev(uint32_t abbrev_w, uint32_t abbrev_id, const uint8_t *data, size_t len);

  const bs_mem::Vec<uint8_t> &bytes() const { return buf_; }
  bs_mem::Vec<uint8_t> take_bytes();

  static uint64_t encode_svbr(int64_t val);

 private:
  bs_mem::Vec<uint8_t> buf_;
  uint8_t cur_byte_ = 0;
  uint32_t bit_count_ = 0;
};

}  // namespace bs::mir

#endif  // BS_MIR_BITSTREAM_H
