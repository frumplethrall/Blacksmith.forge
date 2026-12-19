// bs_mir_bitstream.cpp: LLVM bitstream serialization primitives (VBR, blocks, records, blobs).
#include "bs_smelter_bitstream.hpp"

#include <string.h>

namespace bs::mir {

BitstreamWriter::BitstreamWriter() {
  buf_.reserve(4096);
}

uint64_t BitstreamWriter::encode_svbr(int64_t val) {
  if (val >= 0) return static_cast<uint64_t>(val) << 1;
  // Negated as unsigned, so INT64_MIN doesn't overflow: it encodes as 1, the form LLVM's reader expects.
  return ((~static_cast<uint64_t>(val) + 1ull) << 1) | 1ull;
}

void BitstreamWriter::write_bytes_raw(const uint8_t *data, size_t len) {
  align32();
  buf_.insert(buf_.end(), data, data + len);
}

void BitstreamWriter::write_bits(uint64_t val, uint32_t width) {
  while (width > 0u) {
    const uint32_t room = 8u - bit_count_;
    const uint32_t take = width < room ? width : room;
    const uint8_t mask = static_cast<uint8_t>((1u << take) - 1u);
    cur_byte_ |= static_cast<uint8_t>((val & mask) << bit_count_);
    bit_count_ += take;
    val >>= take;
    width -= take;
    if (bit_count_ == 8u) {
      buf_.push_back(cur_byte_);
      cur_byte_ = 0;
      bit_count_ = 0;
    }
  }
}

void BitstreamWriter::write_vbr(uint64_t val, uint32_t width) {
  const uint64_t mask = (1ull << (width - 1u)) - 1ull;
  const uint64_t cont = 1ull << (width - 1u);
  for (;;) {
    const uint64_t chunk = val & mask;
    val >>= (width - 1u);
    if (val != 0u) {
      write_bits(chunk | cont, width);
    } else {
      write_bits(chunk, width);
      break;
    }
  }
}

void BitstreamWriter::align32() {
  if (bit_count_ != 0u) {
    buf_.push_back(cur_byte_);
    cur_byte_ = 0;
    bit_count_ = 0;
  }
  while ((buf_.size() & 3u) != 0u) {
    buf_.push_back(0);
  }
}

void BitstreamWriter::append(const BitstreamWriter &other) {
  for (uint8_t byte : other.buf_) {
    write_bits(byte, 8u);
  }
  write_bits(other.cur_byte_, other.bit_count_);
}

size_t BitstreamWriter::enter_block(uint32_t block_id, uint32_t outer_abbrev_w,
                                    uint32_t inner_abbrev_w) {
  write_bits(1u, outer_abbrev_w);  // ENTER_SUBBLOCK
  write_vbr(block_id, 8u);
  write_vbr(inner_abbrev_w, 4u);
  align32();
  const size_t len_pos = buf_.size();
  buf_.resize(len_pos + 4u, 0);
  return len_pos;
}

void BitstreamWriter::exit_block(size_t len_pos, uint32_t inner_abbrev_w) {
  write_bits(0u, inner_abbrev_w);  // END_BLOCK
  align32();
  const uint32_t words = static_cast<uint32_t>((buf_.size() - (len_pos + 4u)) / 4u);
  buf_[len_pos + 0u] = static_cast<uint8_t>(words & 0xFFu);
  buf_[len_pos + 1u] = static_cast<uint8_t>((words >> 8) & 0xFFu);
  buf_[len_pos + 2u] = static_cast<uint8_t>((words >> 16) & 0xFFu);
  buf_[len_pos + 3u] = static_cast<uint8_t>((words >> 24) & 0xFFu);
}

void BitstreamWriter::emit_record(uint32_t abbrev_w, uint32_t code,
                                  const uint64_t *ops, size_t count) {
  write_bits(3u, abbrev_w);  // UNABBREV_RECORD
  write_vbr(code, 6u);
  write_vbr(count, 6u);
  for (size_t i = 0; i < count; i++) {
    write_vbr(ops[i], 6u);
  }
}

void BitstreamWriter::emit_record(uint32_t abbrev_w, uint32_t code,
                                  std::initializer_list<uint64_t> ops) {
  emit_record(abbrev_w, code, ops.begin(), ops.size());
}

void BitstreamWriter::emit_record_str(uint32_t abbrev_w, uint32_t code, bs_mem::StrView text) {
  write_bits(3u, abbrev_w);
  write_vbr(code, 6u);
  write_vbr(text.size(), 6u);
  for (unsigned char ch : text) {
    write_vbr(ch, 6u);
  }
}

void BitstreamWriter::define_blob_abbrev(uint32_t abbrev_w, uint32_t lit_code) {
  write_bits(2u, abbrev_w);  // DEFINE_ABBREV
  write_vbr(2u, 5u);
  write_bits(1u, 1u);
  write_vbr(lit_code, 8u);
  write_bits(0u, 1u);
  write_bits(5u, 3u);  // BLOB
}

void BitstreamWriter::emit_blob_abbrev(uint32_t abbrev_w, uint32_t abbrev_id,
                                       const uint8_t *data, size_t len) {
  write_bits(abbrev_id, abbrev_w);
  write_vbr(len, 6u);
  align32();
  buf_.insert(buf_.end(), data, data + len);
  align32();
}

bs_mem::Vec<uint8_t> BitstreamWriter::take_bytes() {
  align32();
  return std::move(buf_);
}

}  // namespace bs::mir
