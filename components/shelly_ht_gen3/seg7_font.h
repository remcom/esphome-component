#pragma once

// 7-segment character tables. Bit 6..0 = segment A (top), B (top right), C (bottom right),
// D (bottom), E (bottom left), F (top left), G (middle).
//
// seg7alpha is from oxynatOr/esphome-shelly_ht_gen3 (MIT): every letter differs from every
// digit and from every other letter. classic is the traditional alphabet (O = 0, S = 5, ...).

#include <cstddef>
#include <cstdint>

namespace esphome::shelly_ht_gen3 {

static constexpr uint8_t SEG7_BLANK = 0x00;
static constexpr uint8_t SEG7_MINUS = 0x01;
static constexpr uint8_t SEG7_DOT = 0x04;
static constexpr uint8_t SEG7_EQUAL = 0x09;
static constexpr uint8_t SEG7_COLON = 0x48;
static constexpr uint8_t SEG7_ASTERISK = 0x49;

/// Digits 0-9, the same in every font
static constexpr uint8_t SEG7_DIGITS[10] = {0x7E, 0x30, 0x6D, 0x79, 0x33, 0x5B, 0x5F, 0x70, 0x7F, 0x7B};

/// seg7alpha letters A-Z (upper and lower case look the same)
static constexpr uint8_t SEG7ALPHA_LETTERS[26] = {
    0x77, 0x1F, 0x4E, 0x3D, 0x4F, 0x47, 0x5E, 0x37, 0x06, 0x38, 0x57, 0x0E, 0x66,  // A-M
    0x15, 0x1D, 0x67, 0x7A, 0x05, 0x4B, 0x0F, 0x3C, 0x2A, 0x2B, 0x14, 0x3B, 0x6C,  // N-Z
};

struct Seg7Symbol {
  char c;
  uint8_t code;
};

/// seg7alpha punctuation
static constexpr Seg7Symbol SEG7ALPHA_SYMBOLS[] = {
    {'.', SEG7_DOT}, {',', 0x18}, {';', 0x28}, {':', SEG7_COLON}, {'!', 0x69},  {'?', 0x61}, {'+', 0x31}, {'-', 0x01},
    {'=', 0x09},     {'*', 0x49}, {'#', 0x36}, {'/', 0x25},       {'\\', 0x13}, {'_', 0x08}, {'(', 0x4E}, {')', 0x78},
    {'\'', 0x02},    {'"', 0x22}, {'<', 0x42}, {'>', 0x60},       {'%', 0x12},  {'@', 0x74},
};

/// classic letters and punctuation; case matters where both forms exist (C/c, H/h, O/o, U/u)
static constexpr Seg7Symbol CLASSIC_SYMBOLS[] = {
    {'A', 0x77}, {'a', 0x77}, {'B', 0x1F}, {'b', 0x1F}, {'C', 0x4E}, {'c', 0x0D}, {'D', 0x3D}, {'d', 0x3D}, {'E', 0x4F},
    {'e', 0x4F}, {'F', 0x47}, {'f', 0x47}, {'G', 0x5E}, {'g', 0x5E}, {'H', 0x37}, {'h', 0x17}, {'I', 0x06}, {'i', 0x06},
    {'J', 0x38}, {'j', 0x38}, {'L', 0x0E}, {'l', 0x0E}, {'N', 0x15}, {'n', 0x15}, {'O', 0x7E}, {'o', 0x1D}, {'P', 0x67},
    {'p', 0x67}, {'Q', 0x73}, {'q', 0x73}, {'R', 0x05}, {'r', 0x05}, {'S', 0x5B}, {'s', 0x5B}, {'T', 0x0F}, {'t', 0x0F},
    {'U', 0x3E}, {'u', 0x1C}, {'Y', 0x3B}, {'y', 0x3B}, {'-', 0x01}, {'_', 0x08},
};

template<size_t N> constexpr uint8_t seg7_lookup(const Seg7Symbol (&table)[N], char c) {
  for (const auto &symbol : table) {
    if (symbol.c == c)
      return symbol.code;
  }
  return SEG7_BLANK;
}

constexpr uint8_t seg7alpha_encode(char c) {
  if (c >= '0' && c <= '9')
    return SEG7_DIGITS[c - '0'];
  if (c >= 'A' && c <= 'Z')
    return SEG7ALPHA_LETTERS[c - 'A'];
  if (c >= 'a' && c <= 'z')
    return SEG7ALPHA_LETTERS[c - 'a'];
  return seg7_lookup(SEG7ALPHA_SYMBOLS, c);
}

constexpr uint8_t classic_encode(char c) {
  if (c >= '0' && c <= '9')
    return SEG7_DIGITS[c - '0'];
  return seg7_lookup(CLASSIC_SYMBOLS, c);
}

}  // namespace esphome::shelly_ht_gen3
