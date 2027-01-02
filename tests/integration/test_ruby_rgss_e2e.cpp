// SPDX-License-Identifier: MIT
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "host/audio_headless.hpp"
#include "host/graphics_headless.hpp"
#include "host/input_headless.hpp"
#include "pocketxp/compat/ruby18_rewriter.hpp"
#include "pocketxp/ruby/engine.hpp"
#include "pxp_writer.hpp"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s (%s)\n", msg, expr);
        ++g_failures;
    }
}

#define CHECK(expr, msg) check((expr), #expr, (msg))

void write_text_file(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void write_le16(std::vector<std::uint8_t>& buf, std::uint16_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void write_le32(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void write_synthetic_wav(const fs::path& path, std::uint32_t sample_rate = 22050, double seconds = 4.0) {
    const std::uint32_t num_samples = static_cast<std::uint32_t>(sample_rate * seconds);
    const std::uint32_t data_bytes = num_samples * 2u;
    std::vector<std::uint8_t> wav;
    wav.reserve(44 + data_bytes);

    wav.insert(wav.end(), {'R', 'I', 'F', 'F'});
    write_le32(wav, 36 + data_bytes);
    wav.insert(wav.end(), {'W', 'A', 'V', 'E'});
    wav.insert(wav.end(), {'f', 'm', 't', ' '});
    write_le32(wav, 16);
    write_le16(wav, 1);  // PCM
    write_le16(wav, 1);  // mono
    write_le32(wav, sample_rate);
    write_le32(wav, sample_rate * 2u);
    write_le16(wav, 2);
    write_le16(wav, 16);
    wav.insert(wav.end(), {'d', 'a', 't', 'a'});
    write_le32(wav, data_bytes);

    for (std::uint32_t i = 0; i < num_samples; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sample_rate);
        const auto s = static_cast<std::int16_t>(std::sin(2.0 * 3.14159265358979 * 440.0 * t) * 12000.0);
        write_le16(wav, static_cast<std::uint16_t>(s));
    }

    fs::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
}

void write_synthetic_tileset(const fs::path& path, std::uint32_t w, std::uint32_t h) {
    std::vector<std::uint8_t> rgba(w * h * 4, 255);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4;
            const bool checker = (((x / 16) + (y / 16)) & 1) != 0;
            rgba[off + 0] = checker ? 48 : 88;
            rgba[off + 1] = checker ? 132 : 178;
            rgba[off + 2] = checker ? 72 : 96;
            rgba[off + 3] = 255;
        }
    }
    std::string err;
    CHECK(pocketxp::ruby::EngineRuntime::write_png_file(path.string(), rgba.data(), w, h, &err),
          "write synthetic tileset PNG");
}

void write_synthetic_sprite(const fs::path& path) {
    const std::uint32_t w = 32;
    const std::uint32_t h = 32;
    std::vector<std::uint8_t> rgba(w * h * 4, 0);
    for (std::uint32_t y = 2; y < h - 2; ++y) {
        for (std::uint32_t x = 2; x < w - 2; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4;
            rgba[off + 0] = 240;
            rgba[off + 1] = 80;
            rgba[off + 2] = 60;
            rgba[off + 3] = 255;
        }
    }
    std::string err;
    CHECK(pocketxp::ruby::EngineRuntime::write_png_file(path.string(), rgba.data(), w, h, &err),
          "write synthetic sprite PNG");
}

void write_synthetic_windowskin(const fs::path& path) {
    const std::uint32_t w = 192;
    const std::uint32_t h = 128;
    std::vector<std::uint8_t> rgba(w * h * 4, 0);
    // Fill background area (0..128, 0..128) and frame area (128..192, 0..64)
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < 128; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4;
            rgba[off + 0] = 30;
            rgba[off + 1] = 50;
            rgba[off + 2] = 120;
            rgba[off + 3] = 220;
        }
    }
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 128; x < 192; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4;
            rgba[off + 0] = 220;
            rgba[off + 1] = 220;
            rgba[off + 2] = 240;
            rgba[off + 3] = 255;
        }
    }
    std::string err;
    CHECK(pocketxp::ruby::EngineRuntime::write_png_file(path.string(), rgba.data(), w, h, &err),
          "write synthetic windowskin PNG");
}

std::size_t count_non_black_pixels(const std::vector<std::uint8_t>& rgba) {
    std::size_t count = 0;
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        if (rgba[i] > 0 || rgba[i + 1] > 0 || rgba[i + 2] > 0) {
            ++count;
        }
    }
    return count;
}

bool build_scripts_rxdata(pocketxp::ruby::CRubyVm& vm, const fs::path& dest_path) {
    // Use CRuby's Marshal + Zlib directly to build a genuine RGSS1 Scripts.rxdata.
    const std::string builder_rb = R"RUBY(
require 'zlib'

legacy18_src = <<~'SRC18'
  def test_legacy_case(val)
    case val
    when 1: 'matched_one'
    when 2: 'matched_two'
    else 'other'
    end
  end
SRC18

# CRLF legacy script with an ASCII-range regex that CRuby 3.1 rejects under
# UTF-8 ("invalid multibyte escape"); must be retried under ASCII-8BIT.
legacy_multibyte_src = [
  'class LegacyPatternHolder',
  '  PATTERN = /[\x00-\x1f\x7f-\x9f]/',
  '  def self.control?(s)',
  '    !(s =~ PATTERN).nil?',
  '  end',
  'end',
  'LEGACY_MULTIBYTE_OK = true'
].join("\r\n") + "\r\n"

# Ruby 1.8-3.0 accepted `next` inside a `def` outside a loop; the runtime
# rewrites it to `return` when CRuby 3.1 rejects it.
legacy_early_exit_src = "def legacy_early_exit(flag); if flag; next; end; 42; end\n"

main_src = <<~'MAIN'
  raise 'MKXP missing' unless defined?(MKXP) && MKXP.is_a?(Module) && MKXP.respond_to?(:puts)
  raise '$MKXP global missing' unless $MKXP == true
  MKXP.puts('PocketXP E2E MKXP.puts check')
  raise 'CFG mismatch' unless CFG.equal?(System::CONFIG)
  raise 'MiniFFI missing' unless MiniFFI == Win32API
  raise 'customKey missing' unless System::CONFIG['customKey'] == 'pxp-e2e'
  raise 'System::VERSION semver mismatch' unless System::VERSION.start_with?('2.4.2')
  raise 'System::VERSION tag missing' unless System::VERSION.include?('pocketxp')
  raise 'MKXP::VERSION semver mismatch' unless MKXP::VERSION.start_with?('2.4.2')
  raise 'PocketXP::VERSION mismatch' unless PocketXP::VERSION == '0.1.0'
  raise 'Bitmap.max_size invalid' unless Bitmap.max_size >= 1024
  raise 'uptime invalid' unless System.uptime >= 0.0
  raise 'is_really_windows?' unless System.is_really_windows? == false
  raise 'Ruby 1.8 rewrite failed' unless test_legacy_case(1) == 'matched_one'
  raise 'legacy multibyte script not loaded' unless defined?(LEGACY_MULTIBYTE_OK)
  raise 'legacy regex pattern not loaded' unless LegacyPatternHolder.control?("\x01")
  raise 'legacy_early_exit(true) failed' unless legacy_early_exit(true).nil?
  raise 'legacy_early_exit(false) failed' unless legacy_early_exit(false) == 42

  # Ruby 1.8 thread-critical compatibility surface
  raise 'Thread.critical default' unless Thread.critical == false
  Thread.critical = true
  raise 'Thread.critical= true' unless Thread.critical == true
  Thread.critical = false
  raise 'Thread.critical= false' unless Thread.critical == false
  raise 'Thread.exclusive return value' unless Thread.exclusive { 123 } == 123
  exclusive_raised = false
  begin
    Thread.exclusive { raise 'exclusive-inner' }
  rescue RuntimeError => e
    exclusive_raised = e.message == 'exclusive-inner'
  end
  raise 'Thread.exclusive did not propagate exception' unless exclusive_raised

  # Marshal round-trips for all RGSS1 value classes
  t = Table.new(4, 3, 2)
  t[2, 1, 1] = 1234
  t2 = Marshal.load(Marshal.dump(t))
  raise 'Table round-trip failed' unless t2[2, 1, 1] == 1234 && t2.xsize == 4 && t2.ysize == 3 && t2.zsize == 2
  t2.resize(6, 2)
  raise 'Table resize failed' unless t2.xsize == 6 && t2.ysize == 2 && t2.zsize == 1 && t2[2, 1, 0] == 0

  c = Color.new(10, 20, 30, 200)
  c2 = Marshal.load(Marshal.dump(c))
  raise 'Color round-trip failed' unless c2 == c

  tn = Tone.new(12, -24, 36, 48)
  tn2 = Marshal.load(Marshal.dump(tn))
  raise 'Tone round-trip failed' unless tn2 == tn

  rc = Rect.new(4, 8, 32, 64)
  rc2 = Marshal.load(Marshal.dump(rc))
  raise 'Rect round-trip failed' unless rc2 == rc
  rc2.empty
  raise 'Rect#empty failed' unless rc2.width == 0 && rc2.height == 0

  # VFS transparency shim checks
  raise 'File.exist? Game.ini failed' unless File.exist?('Game.ini')
  raise 'IO.binread failed' unless IO.binread('Game.ini').include?('SyntheticE2E')
  opened_txt = File.open('Game.ini', 'rb') { |f| f.read }
  raise 'File.open block failed' unless opened_txt.include?('SyntheticE2E')

  # Exercise the native stream, including its seek and EOF rules, even for
  # archives small enough for File.open to normally return StringIO.
  stream = PocketXP::VfsReadStream.open('Game.ini')
  buf = 'stale'.dup
  raise 'stream read into buffer' unless stream.read(3, buf).equal?(buf) && buf == '[Ga'
  stream.seek(-2, IO::SEEK_CUR)
  raise 'stream seek' unless stream.readpartial(3) == 'Gam'
  stream.seek(0, IO::SEEK_END)
  raise 'stream EOF' unless stream.eof? && stream.read(0) == '' && stream.read(1).nil?
  raise 'stream buffer EOF' unless stream.read(nil, buf).equal?(buf) && buf.empty?
  begin
    stream.readpartial(1)
    raise 'readpartial missed EOF'
  rescue EOFError
  end
  stream.rewind
  raise 'stream rewind' unless stream.getbyte == 91 && stream.pos == 1
  stream.close
  raise 'stream close' unless stream.closed?
  begin
    stream.read
    raise 'read after close'
  rescue IOError
  end

  File.open('Data/range.bin', 'rb') do |io|
    raise 'range first byte' unless io.getbyte == 65
    io.seek(8190)
    raise 'range crosses cache boundary' unless io.read(6) == 'ABCDEF'
    io.seek(-3, IO::SEEK_END)
    raise 'range tail' unless io.read(7) == 'XYZ' && io.eof?
    io.rewind
    raise 'range direct read' unless io.read(8192).end_with?('AB')
    raise 'range after direct read' unless io.read(4) == 'CDEF'
  end

  # Ruby 1.8 IO#getc / IO#readchar return Integer bytes (RGSS1 semantics)
  vfs_getc = File.open('Game.ini', 'rb') do |f|
    first = f.getc
    second = f.readchar
    raise 'VFS File#getc not Integer' unless first.is_a?(Integer)
    rest = f.read
    eof_getc = f.getc
    eof_readchar = begin
      f.readchar
      false
    rescue EOFError
      true
    end
    [first, second, rest, eof_getc, eof_readchar]
  end
  raise 'VFS getc mismatch' unless vfs_getc[0] == '['.ord && vfs_getc[1] == 'G'.ord
  raise 'VFS getc consumed wrong bytes' unless vfs_getc[2].start_with?('ame]')
  raise 'VFS getc EOF mismatch' unless vfs_getc[3].nil? && vfs_getc[4]

  sio = StringIO.new("\x01\x02\xff")
  raise 'StringIO#getc not Integer' unless sio.getc == 1
  raise 'StringIO#readchar not Integer' unless sio.readchar == 2
  raise 'StringIO#getc high byte' unless sio.getc == 255
  raise 'StringIO#getc EOF' unless sio.getc.nil?
  sio_eof = begin
    sio.readchar
    false
  rescue EOFError
    true
  end
  raise 'StringIO#readchar EOFError' unless sio_eof

  rd, wr = IO.pipe
  wr.write("\x03\x04")
  wr.close
  raise 'IO#getc not Integer' unless rd.getc == 3
  raise 'IO#readchar not Integer' unless rd.readchar == 4
  raise 'IO#getc EOF' unless rd.getc.nil?
  io_eof = begin
    rd.readchar
    false
  rescue EOFError
    true
  end
  rd.close
  raise 'IO#readchar EOFError' unless io_eof

  # Header-parser idiom: numeric byte drives Integer#times over segment table
  hdr = StringIO.new("\x00\x00\x00\x00\x03\x0a\x14\x1e")
  hdr.read(4)
  seg_count = hdr.getc
  raise 'header segment count not Integer' unless seg_count == 3
  seg_sum = 0
  seg_count.times { seg_sum += hdr.getc }
  raise 'header segment loop mismatch' unless seg_sum == 60

  # Ruby 1.8 byte-oriented String#[] indexing (RGSS1 binary parser idiom)
  page_header = 'OggS' + ("\x00" * 22) + "\x01"
  raise 'page header size' unless page_header.bytesize == 27
  page_segments = page_header[26]
  raise 'String#[] must stay String-compatible' unless page_segments.is_a?(String)
  raise 'String#[] string equality' unless page_header[0] == 'O' && page_header[0, 4] == 'OggS'
  raise 'String#[] integer equality' unless page_segments == 1 && page_header[0] == 79
  times_seen = 0
  page_segments.times { |i| times_seen += i + 1 }
  raise 'String#[] Integer#times' unless times_seen == 1
  # Ensure monkey-patching String#getbyte -> self[i] (common Ruby 1.8 shim) never recurses
  String.class_eval do
    alias_method :__e2e_saved_getbyte, :getbyte
    def getbyte(idx); self[idx]; end
  end
  begin
    patched_loops = 0
    page_header[26].times { patched_loops += 1 }
    raise 'String#getbyte monkey-patch recursion guard failed' unless patched_loops == 1 && (0 < page_header[26])
  ensure
    String.class_eval do
      alias_method :getbyte, :__e2e_saved_getbyte
      remove_method :__e2e_saved_getbyte
    end
  end
  raise 'String#[] slice' unless page_header.slice(0) == 'O' && page_header.slice(26) == 1
  raise 'String#[] nil bounds' unless 'abc'[9].nil?

  # Modern Ruby 3 string operations keep working on indexed characters
  modern_char = 'OggS'[0]
  raise 'String#[] modern concat' unless modern_char + 'K' == 'OK'
  raise 'String#[] modern compare' unless modern_char == 'O' && modern_char < 'P'
  raise 'String#[] modern case' unless modern_char.upcase == 'O'
  raise 'String#[] modern encoding' unless "\xff".b[0].encoding == Encoding::ASCII_8BIT

  # Legacy byte arithmetic, bitwise flags and integer coercion
  seg_table = "\x0a\x14\x1e"
  seg_total = 0
  3.times { |i| seg_total += seg_table[i] }
  raise 'String#[] byte arithmetic' unless seg_total == 60
  flags = "\x05"[0]
  raise 'String#[] bitwise' unless (flags & 1) == 1 && (flags | 2) == 7 && (flags ^ 4) == 1 && (flags >> 1) == 2
  raise 'String#[] comparison' unless flags > 4 && flags <= 5 && flags != 4 && (flags <=> 5) == 0
  flag_case = case flags
              when 1 then 'one'
              when 5 then 'five'
              else 'other'
              end
  raise 'String#[] Integer#=== case' unless flag_case == 'five'

  # Legacy length-prefixed table read (String#[] result used as Integer)
  page_io = StringIO.new("\x03\x0a\x14\x1e" + ('x' * 60))
  count_byte = page_io.getc
  table = page_io.read(count_byte)
  table_sum = 0
  count_byte.times { |i| table_sum += table[i] }
  raise 'segment table sum mismatch' unless table_sum == 60
  payload = page_io.read(table[0])
  raise 'segment read length coercion' unless payload == 'x' * 10

  # C-level String#[] / String#slice must preserve $~ and $1 in caller frame
  markup = 'alpha <tag>beta</tag> gamma'
  found = []
  cursor_txt = markup
  while cursor_txt[/<(\/?)(\w+)>/]
    found << [$~.pre_match, $1, $2]
    cursor_txt = $~.post_match
  end
  raise 'String#[] regexp $~ not preserved' unless found == [['alpha ', '', 'tag'], ['beta', '/', 'tag']]
  sliced_match = 'abc123def'.slice(/(\d+)/)
  raise 'String#slice regexp $~ not preserved' unless sliced_match == '123' && $1 == '123'

  # IO -> StringIO mixin mirroring (e.g., binary reader mixins on VFS File.open)
  module SyntheticIOMixin
    def pxp_read_u16_le
      b = read(2)
      return 0 unless b && b.bytesize == 2
      b.getbyte(0) | (b.getbyte(1) << 8)
    end
  end
  IO.send(:include, SyntheticIOMixin)
  raise 'StringIO missing IO mixin' unless StringIO.new("\x34\x12").pxp_read_u16_le == 0x1234
  File.open('Game.ini', 'rb') do |f|
    raise 'VFS File.open missing IO mixin' unless f.pxp_read_u16_le == ('['.ord | ('G'.ord << 8))
  end

  # ENV['TEMP'] / ENV['TMP'] fallback and pre-initialized RPG::Cache
  raise 'ENV[TEMP] empty' if ENV['TEMP'].nil? || ENV['TEMP'].empty?
  raise 'ENV[TMP] empty' if ENV['TMP'].nil? || ENV['TMP'].empty?
  raise 'RPG::Cache missing' unless defined?(RPG::Cache) && RPG::Cache.respond_to?(:clear)
  raise 'RPG::Cache @cache not Hash' unless RPG::Cache.instance_variable_get(:@cache).is_a?(Hash)
  RPG::Cache.clear
  raise 'RPG::Cache.clear did not reset @cache' unless RPG::Cache.instance_variable_get(:@cache).empty?

  # Extended RGSS1 runtime API surface: Input aliases, HTTPLite, MKXPError, Bitmap anim, Sprite pattern, Audio 5-arg
  raise 'Input::ACTION mismatch' unless Input::ACTION == Input::A && Input::BACK == Input::B && Input::USE == Input::C
  raise 'Input::JUMP/SPECIAL/AUX mismatch' unless Input::JUMPUP == Input::X && Input::JUMPDOWN == Input::Y && Input::SPECIAL == Input::Z && Input::AUX1 == Input::L && Input::AUX2 == Input::R
  raise 'Input::MOUSE constants missing' unless Input::MOUSELEFT == 38 && Input::MOUSEMIDDLE == 39 && Input::MOUSERIGHT == 40
  raise 'MKXPError missing' unless defined?(MKXPError) && MKXPError < StandardError
  parsed = HTTPLite::JSON.parse('{"vsync": true, "n": 42}')
  raise 'HTTPLite::JSON.parse mismatch' unless parsed['vsync'] == true && parsed['n'] == 42
  bad_json = false
  begin
    HTTPLite::JSON.parse('{bad')
  rescue HTTPLite::JSON::ParserError
    bad_json = true
  end
  raise 'HTTPLite::JSON::ParserError not raised' unless bad_json
  raise 'HTTPLite.get stub failed' unless HTTPLite.get('http://invalid')['status'] == 0

  # VFS stream byte indexing
  vfs_first = File.open('Game.ini', 'rb') { |f| f.read(1)[0] }
  raise 'VFS String#[] byte mismatch' unless vfs_first == '['.ord
  vfs_loops = 0
  File.open('Game.ini', 'rb') { |f| f.read(1)[0].times { vfs_loops += 1 } }
  raise 'VFS String#[] times mismatch' unless vfs_loops == '['.ord

  # Legacy RGSS1 warning noise filter with genuine warnings preserved
  warn_saved = $stderr
  warn_capture = StringIO.new
  $stderr = warn_capture
  begin
    Warning.warn("Legacy.rb:1: warning: already initialized constant Legacy::X\n")
    Warning.warn("Legacy.rb:2: warning: previous definition of X was here\n")
    Warning.warn("Legacy.rb:3: warning: found `= literal' in conditional, should be ==\n")
    raise 'legacy warning noise leaked' unless warn_capture.string.empty?
    Warning.warn("Legacy.rb:4: warning: genuine diagnostic\n")
    raise 'genuine warning dropped' unless warn_capture.string.include?('genuine diagnostic')
  ensure
    $stderr = warn_saved
  end

  # Bitmap API checks
  b_tmp = Bitmap.new(16, 16)
  b_tmp.fill_rect(0, 0, 16, 16, Color.new(255, 0, 0, 255))
  b_tmp.gradient_fill_rect(0, 0, 16, 8, Color.new(0, 255, 0), Color.new(0, 0, 255), true)
  b_tmp.hue_change(30)
  b_tmp.blur
  b_tmp.radial_blur(15, 2)
  raw = b_tmp.raw_data
  raise 'raw_data size mismatch' unless raw.bytesize == 16 * 16 * 4
  b_tmp.raw_data = raw
  b_clone = b_tmp.clone
  raise 'clone mismatch' unless b_clone.width == 16 && !b_tmp.mega?
  raise 'Bitmap animated? default' unless !b_tmp.animated? && !b_tmp.playing? && b_tmp.frame_count == 1 && b_tmp.current_frame == 0
  b_tmp.play
  b_tmp.stop
  b_tmp.goto_and_play(0)
  b_tmp.goto_and_stop(0)
  b_tmp.frame_rate = 12.0
  b_tmp.looping = true
  b_tmp.dispose
  raise 'dispose failed' unless b_tmp.disposed?

  # save_data / load_data round-trip (including Ruby 1.8 ASCII-8BIT UTF-8 text re-tagging)
  legacy_utf8 = "pidi\xC3\xB3".dup.force_encoding(Encoding::ASCII_8BIT)
  raw_bin = "\xFF\xFE\x00\x01".dup.force_encoding(Encoding::ASCII_8BIT)
  save_data({ 'score' => 777, 'pos' => Rect.new(1, 2, 3, 4), 'txt' => legacy_utf8, 'bin' => raw_bin }, 'e2e_save.rxdata')
  loaded = load_data('e2e_save.rxdata')
  nested = load_data('Data/legacy.rxdata')
  raise 'streamed encoding' unless nested[0].encoding == Encoding::UTF_8 && nested[0].length == 5
  raise 'streamed references' unless nested[1].equal?(nested) && nested[2].equal?(nested[0])
  raise 'save/load mismatch' unless loaded['score'] == 777 && loaded['pos'] == Rect.new(1, 2, 3, 4)
  raise 'load_data UTF-8 retag failed' unless loaded['txt'].encoding == Encoding::UTF_8 && loaded['txt'].scan(/./m).length == 5
  raise 'load_data binary corrupted' unless loaded['bin'].encoding == Encoding::ASCII_8BIT && loaded['bin'].bytes == [0xFF, 0xFE, 0x00, 0x01]

  # Scene graph: Viewport + Tilemap + Sprite + Window
  vp = Viewport.new(0, 0, 640, 480)
  vp.tone.set(5, 0, -5, 0)

  tm = Tilemap.new(vp)
  tm.tileset = Bitmap.new('Graphics/Tilesets/test_tiles')
  tm.autotiles[0] = Bitmap.new(96, 128)
  map = Table.new(20, 15, 3)
  (0...15).each do |y|
    (0...20).each do |x|
      map[x, y, 0] = 384 + ((x + y) % 8)
    end
  end
  tm.map_data = map
  tm.priorities = Table.new(512)
  tm.ox = 0
  tm.oy = 0

  sp = Sprite.new(vp)
  sp.bitmap = Bitmap.new('Graphics/Characters/hero')
  sp.src_rect.set(0, 0, 32, 32)
  sp.color.set(255, 255, 255, 32)
  sp.x = 120
  sp.y = 100
  sp.z = 50
  sp.wave_amp = 2
  sp.bush_depth = 4
  sp.flash(Color.new(255, 255, 0, 128), 3)
  sp.pattern = b_clone
  sp.pattern_opacity = 128
  sp.pattern_blend_type = 1
  sp.pattern_scroll_x = 4
  sp.pattern_scroll_y = -2
  sp.pattern_zoom_x = 1.5
  sp.pattern_zoom_y = 2.0
  sp.pattern_tile = false
  raise 'Sprite pattern props mismatch' unless sp.pattern.equal?(b_clone) && sp.pattern_opacity == 128 && sp.pattern_blend_type == 1 && sp.pattern_scroll_x == 4 && sp.pattern_scroll_y == -2 && sp.pattern_zoom_x == 1.5 && sp.pattern_zoom_y == 2.0 && sp.pattern_tile == false

  win = Window.new(vp)
  win.windowskin = Bitmap.new('Graphics/Windowskins/skin')
  win.contents = Bitmap.new(200, 64)
  win.contents.draw_text(0, 0, 200, 32, 'PocketXP E2E', 1)
  win.contents.draw_text(Rect.new(0, 32, 200, 32), 'RGSS1 OK', 0)
  ts = win.contents.text_size('PocketXP')
  raise 'text_size invalid' unless ts.width > 0 && ts.height > 0
  win.x = 32
  win.y = 300
  win.width = 232
  win.height = 96
  win.z = 100
  win.openness = 255
  win.cursor_rect.set(0, 0, 80, 24)

  Audio.bgm_play('Audio/BGM/theme', 80, 100, 0, 0)
  Audio.bgm_fade(10, 0)
  _pos = Audio.bgm_pos(0)
  Audio.bgm_play('Audio/BGM/theme', 80, 100)

  # Win32API in-place mutable buffer test
  Input.update
  raise 'Input.press?(Input::MOUSELEFT) failed' unless Input.press?(Input::MOUSELEFT)
  get_cursor = Win32API.new('user32', 'GetCursorPos', 'p', 'i')
  buf = "\x00" * 8
  rc_api = get_cursor.call(buf)
  raise 'Win32API GetCursorPos failed' unless rc_api == 1
  mx, my = buf.unpack('ll')
  raise "Win32API buffer mismatch: got #{mx},#{my}" unless mx == 200 && my == 150

  # Graphics freeze + transition + snap_to_bitmap
  Graphics.freeze
  Graphics.transition(4)

  saw_c_trigger = false
  saw_action_trigger = false
  10.times do |i|
    Graphics.update
    # Standard RGSS1 loops call Input.update immediately after Graphics.update;
    # trigger edges from this frame must not be swallowed.
    Input.update
    saw_c_trigger = true if Input.trigger?(:C) && Input.trigger?(Input::C)
    saw_action_trigger = true if Input.trigger?(:ACTION)
    sp.x += 4
    sp.update
    tm.ox += 2
    tm.update
    win.update
  end

  raise 'Input.trigger?(:C) not seen' unless saw_c_trigger
  raise 'Input.trigger?(:ACTION) not seen' unless saw_action_trigger
  raise 'Input.mouse_x mismatch' unless Input.mouse_x == 200 && Input.mouse_y == 150
  raise 'Input.raw_key_states mismatch' unless Input.raw_key_states.size == 256
  raise 'Audio.bgm_pos did not advance' unless Audio.bgm_pos > 0

  snap = Graphics.snap_to_bitmap
  raise 'snap_to_bitmap size mismatch' unless snap.width == 640 && snap.height == 480

  # Ensure RGSS1 Font defaults and proxies work
  Font.default_size = 20
  f = Font.new
  f.color.red = 123
  raise 'Font color proxy failed' unless f.color.red == 123

  win.dispose
  sp.dispose
  tm.dispose
  vp.dispose
  snap.dispose
  Audio.bgm_stop(0)
MAIN

entries = [
  [100, 'Legacy18', Zlib::Deflate.deflate(legacy18_src)],
  [101, 'LegacyMultibyte', Zlib::Deflate.deflate(legacy_multibyte_src)],
  [102, 'LegacyEarlyExit', Zlib::Deflate.deflate(legacy_early_exit_src)],
  [103, 'Main', Zlib::Deflate.deflate(main_src)]
]
dest = '__DEST_PATH__'
File.binwrite(dest, Marshal.dump(entries))
legacy = ["pidi\xC3\xB3".b]
legacy << legacy << legacy[0]
File.binwrite(File.join(File.dirname(dest), 'legacy.rxdata'), Marshal.dump(legacy))
'ok'
)RUBY";

    std::string script = builder_rb;
    const std::string token = "__DEST_PATH__";
    const std::size_t pos = script.find(token);
    if (pos != std::string::npos) {
        std::string escaped = dest_path.string();
        for (auto& c : escaped) {
            if (c == '\\') c = '/';
        }
        script.replace(pos, token.size(), escaped);
    }

    const auto res = vm.eval(script, "(build_scripts_rxdata)", 1);
    if (!res.ok) {
        std::fprintf(stderr, "Failed to build Scripts.rxdata: %s: %s\n",
                     res.error_class.c_str(), res.error_message.c_str());
        return false;
    }
    return true;
}

void run_game_e2e(pocketxp::ruby::CRubyVm& vm,
                  const std::string& label,
                  const fs::path& game_path,
                  const fs::path& save_dir,
                  bool expect_tex_pica) {
    pocketxp::platform::host::GraphicsHeadlessBackend gfx;
    pocketxp::host::AudioHeadless audio;
    pocketxp::host::InputHeadless input;

    // Seed touch pointer before game starts so Win32API GetCursorPos & Input.mouse_x/y read (200, 150).
    // TouchMouseConverter maps 320x240 -> 640x480: (100, 75) => (200, 150).
    input.set_touch(true, 100, 75, false);

    pocketxp::ruby::EngineOptions opts;
    opts.game_path = game_path.string();
    opts.save_dir = save_dir.string();
    opts.max_frames = 60;
    opts.on_frame = [&input](std::uint64_t frame_idx) {
        // Trigger Button::C on frame 5 (after transition's 4 frames).
        input.set_button(pocketxp::pal::Button::C, frame_idx == 5);
        input.set_touch(true, 100, 75, false);
    };

    pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
    std::string init_err;
    CHECK(engine.init(vm, &init_err), (label + ": engine.init").c_str());
    if (!init_err.empty()) {
        std::fprintf(stderr, "init_err (%s): %s\n", label.c_str(), init_err.c_str());
        return;
    }

    // Seed touch pointer after input_.init() resets InputHeadless state.
    input.set_touch(true, 100, 75, false);

    if (expect_tex_pica) {
        std::string bmp_err;
        auto tiles = engine.resolve_bitmap("Graphics/Tilesets/test_tiles", &bmp_err);
        CHECK(tiles && tiles->is_static_packed(), "large packed texture resolves");
        if (tiles) {
            CHECK(tiles->resident_packed_bytes() == 0, "no retained CPU copy after upload");
            auto handle = tiles->pages().front().handle;
            CHECK(gfx.texture_alive(handle), "initial upload from archive scratch");
            gfx.destroy_texture(handle);
            tiles->sync_to_backend(gfx);
            CHECK(gfx.texture_alive(tiles->pages().front().handle), "reload after eviction");
            CHECK(tiles->get_pixel(17, 0).red() == 48, "random tile read after GPU reload");
            tiles->set_pixel(0, 0, pocketxp::rgss::Color(1, 2, 3, 255));
            CHECK(!tiles->is_static_packed() && tiles->get_pixel(255, 1023).red() == 88,
                  "copy-on-write preserves final tile");
        }
        auto strip = engine.resolve_bitmap("Graphics/Tilesets/strip", &bmp_err);
        CHECK(strip && strip->pages().size() == 2, "packed multi-page texture");
        if (strip && strip->pages().size() == 2) {
            CHECK(strip->resident_packed_bytes() == 0, "lazy multi-page storage");
            const pocketxp::rgss::Rect right(1024, 0, 76, 128);
            strip->sync_to_backend(gfx, &right);
            CHECK(!strip->pages()[0].handle && gfx.texture_alive(strip->pages()[1].handle),
                  "only the visible right page is uploaded");
            const auto pixels = strip->raw_data();
            CHECK(pixels.size() == 1100u * 128u * 4u, "multi-page decode dimensions");
            if (pixels.size() == 1100u * 128u * 4u) {
                CHECK(pixels[(1100 + 1023) * 4] == 48 && pixels[(1100 + 1024) * 4] == 88,
                      "horizontal page seam and full image stride");
                CHECK(pixels[pixels.size() - 4] == 48, "padded last page clipped to logical width");
            }
        }
        auto tex_bmp = engine.resolve_bitmap("Graphics/Characters/hero", &bmp_err);
        CHECK(tex_bmp != nullptr, "pxp TEX_PICA hero bitmap resolved");
        if (tex_bmp) {
            CHECK(tex_bmp->is_static_packed(), "pxp TEX_PICA hero bitmap loaded zero-decode (static packed)");
        }
        auto tex_bmp_ext = engine.resolve_bitmap("Graphics/Characters/hero.png", &bmp_err);
        CHECK(tex_bmp_ext != nullptr && tex_bmp_ext->is_static_packed(),
              "pxp TEX_PICA hero.png resolved via extension alias (static packed)");
    }

    const auto run = engine.boot_and_run_scripts();
    if (!run.ok) {
        std::fprintf(stderr, "FAIL (%s): %s: %s\n", label.c_str(),
                     run.error_class.c_str(), run.error_message.c_str());
        for (const auto& bt : run.backtrace) {
            std::fprintf(stderr, "  %s\n", bt.c_str());
        }
    }
    CHECK(run.ok, (label + ": boot_and_run_scripts succeeded").c_str());
    if (expect_tex_pica) {
        CHECK(engine.eval("File.exist?('Graphics/Characters/hero.png')", "(alias_img)", 1).output == "true",
              "pxp TEX_PICA File.exist? with .png extension");
        CHECK(engine.eval("FileTest.exist?('Graphics/Characters/hero.png')", "(alias_ft)", 1).output == "true",
              "pxp TEX_PICA FileTest.exist? with .png extension");
        CHECK(engine.eval("File.exist?('Audio/BGM/theme.wav')", "(alias_aud)", 1).output == "true",
              "pxp AUD_ADPCM File.exist? with .wav extension");
        const auto stream_ev = engine.eval(R"RUBY(
          path = 'Data/stream_test.bin'
          raise 'expected VfsReadStream for >64KiB entry' unless File.open(path, 'rb') { |io| io.is_a?(PocketXP::VfsReadStream) }

          # Validate VfsReadStream.open(path, mode) block semantics & read-only guard.
          saved_io = nil
          PocketXP::VfsReadStream.open(path, 'rb') do |io|
            saved_io = io
            raise 'stream should be open' if io.closed?
          end
          raise 'block form must auto-close stream' unless saved_io && saved_io.closed?
          bad_mode_ok = false
          begin
            PocketXP::VfsReadStream.open(path, 'wb')
          rescue ArgumentError
            bad_mode_ok = true
          end
          raise 'expected ArgumentError on write mode' unless bad_mode_ok

          # Validate seek, pos, tell, read(len, outbuf), outbuf TypeError, getc across
          # the 16 KiB read-ahead boundary, and readpartial EOFError semantics.
          File.open(path, 'rb') do |io|
            raise 'unexpected size' unless io.size == 80 * 1024
            # Check exact xorshift32 sequence byte-for-byte around and across 16 KiB boundary.
            io.seek(16370, IO::SEEK_SET)
            raise 'pos mismatch' unless io.pos == 16370 && io.tell == 16370
            bytes = []
            32.times { bytes << io.getc }
            raise 'getc count mismatch' unless bytes.length == 32 && io.pos == 16402
            io.seek(16370, IO::SEEK_SET)
            raw = io.read(32)
            raise 'getc vs read mismatch across 16KiB boundary' unless raw.bytes == bytes

            # Relative seek + read(n, outbuf) + non-String outbuf TypeError.
            io.seek(-10, IO::SEEK_CUR)
            raise 'SEEK_CUR mismatch' unless io.pos == 16392
            buf = String.new(encoding: Encoding::ASCII_8BIT)
            ret = io.read(16, buf)
            raise 'read outbuf identity mismatch' unless ret.equal?(buf) && buf.bytesize == 16
            bad_buf_ok = false
            begin
              io.read(4, 123)
            rescue TypeError
              bad_buf_ok = true
            end
            raise 'expected TypeError on non-String outbuf' unless bad_buf_ok

            # EOF + readpartial(0) + readpartial(len > 0) raising EOFError.
            io.seek(-10, IO::SEEK_END)
            part = io.readpartial(16)
            raise 'readpartial short tail mismatch' unless part.bytesize == 10 && io.eof?
            raise 'readpartial(0) at EOF should return empty string' unless io.readpartial(0) == ''
            eof_ok = false
            begin
              io.readpartial(1)
            rescue EOFError
              eof_ok = true
            end
            raise 'expected EOFError from readpartial at EOF' unless eof_ok
            raise 'read(1) at EOF should return nil' unless io.read(1).nil?
          end

          # Marshal.load directly from a VFS stream (both VfsReadStream and File.open).
          mpath = 'Data/stream_marshal.rxdata'
          obj1 = PocketXP::VfsReadStream.open(mpath, 'rb') { |io| Marshal.load(io) }
          obj2 = File.open(mpath, 'rb') { |io| Marshal.load(io) }
          raise 'marshal mismatch' unless obj1 == obj2 && obj1['tag'] == 'pxp-stream' && obj1['items'].length == 16

          # VfsReadStream#seek unknown whence must raise Errno::EINVAL.
          einval_ok = false
          PocketXP::VfsReadStream.open(path, 'rb') do |io|
            begin
              io.seek(0, 99)
            rescue Errno::EINVAL
              einval_ok = true
            end
          end
          raise 'expected Errno::EINVAL on invalid whence' unless einval_ok

          # VfsReadStream#gets: multi-byte sep across 256B chunk boundary, chomp:, limit, paragraph mode, nil.
          PocketXP::VfsReadStream.open('Data/gets_test.txt', 'rb') do |io|
            l1 = io.gets("\r\n")
            raise "expected 257-byte CRLF line, got #{l1.bytesize}" unless l1.bytesize == 257 && l1.end_with?("\r\n")
            io.rewind
            l1_chomp = io.gets("\r\n", chomp: true)
            raise 'CRLF chomp failed' unless l1_chomp == ('A' * 255)
            l2 = io.gets('::', chomp: true)
            raise "multi-byte sep failed: #{l2.inspect}" unless l2 == 'BETA'
            l3 = io.gets('::', 4, chomp: true)
            raise "limit sep failed: #{l3.inspect}" unless l3 == 'GAMM'
            rest_gamma = io.gets('::', chomp: true)
            raise "post-limit read failed: #{rest_gamma.inspect}" unless rest_gamma == 'A'
            l4 = io.gets(chomp: true)
            raise "default chomp failed: #{l4.inspect}" unless l4 == 'LINE4'
            p1 = io.gets('', chomp: true)
            raise "paragraph mode failed: #{p1.inspect}" unless p1 == 'PARA1'
            tail = io.gets(nil)
            raise "nil slurp failed: #{tail.inspect}" unless tail == 'END'
            raise 'expected nil at EOF' unless io.gets.nil?
          end

          # Deeply nested load_data graph (depth 150) must not overflow C stack and
          # still re-tags valid UTF-8 strings in a single pass via Marshal.load visitor.
          deep = load_data('Data/deep_nested.rxdata')
          raise 'depth-1 string should be UTF-8' unless deep[0].encoding == Encoding::UTF_8
          cur = deep[1]
          149.times { cur = cur[0] }
          raise 'depth-150 string should be re-tagged UTF-8 intact' unless cur.encoding == Encoding::UTF_8 && cur.bytesize == 6 && cur == "ni\u00F1o!"
          true
        )RUBY", "(vfs_stream_regression)", 1);
        if (!stream_ev.ok) {
            std::fprintf(stderr, "FAIL (%s vfs_stream): %s: %s\n", label.c_str(),
                         stream_ev.error_class.c_str(), stream_ev.error_message.c_str());
        }
        CHECK(stream_ev.ok, "pxp VfsReadStream seek/getc/readpartial/Marshal.load regression");
    }
    CHECK(run.scripts_rewritten >= 1, (label + ": Ruby 1.8 SyntaxError auto-rewritten").c_str());
    CHECK(engine.frame_index() >= 14, (label + ": transition(4) + 10 frames executed").c_str());

    std::vector<std::uint8_t> rgba;
    std::uint32_t w = 0, h = 0;
    CHECK(gfx.snap_to_rgba(rgba, w, h), (label + ": snap_to_rgba").c_str());
    CHECK(w == 640 && h == 480, (label + ": framebuffer dimensions 640x480").c_str());
    const std::size_t non_black = count_non_black_pixels(rgba);
    CHECK(non_black > 50000, (label + ": rendered substantial non-black pixels").c_str());

    engine.shutdown();
}

fs::path uppercase_leaf(const fs::path& path) {
    std::string leaf = path.filename().string();
    for (char& ch : leaf) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }
    return path.parent_path() / leaf;
}

void check_game_path_resolution(pocketxp::ruby::CRubyVm& vm,
                                const std::string& label,
                                const std::string& raw_game_path) {
    pocketxp::platform::host::GraphicsHeadlessBackend gfx;
    pocketxp::host::AudioHeadless audio;
    pocketxp::host::InputHeadless input;

    pocketxp::ruby::EngineOptions opts;
    opts.game_path = raw_game_path;
    opts.max_frames = 0;

    pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
    std::string init_err;
    CHECK(engine.init(vm, &init_err), (label + ": engine.init").c_str());
    if (!init_err.empty()) {
        std::fprintf(stderr, "init_err (%s): %s\n", label.c_str(), init_err.c_str());
    }
    CHECK(engine.vfs_exists("Game.ini"), (label + ": mounted Game.ini").c_str());
    engine.shutdown();
}

}  // namespace

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    const fs::path temp_root = fs::temp_directory_path() / "pocketxp_ruby_rgss_e2e";
    std::error_code ec;
    fs::remove_all(temp_root, ec);

    const fs::path game_dir = temp_root / "game_loose";
    const fs::path save_dir_loose = temp_root / "saves_loose";
    const fs::path save_dir_pxp = temp_root / "saves_pxp";
    const fs::path pxp_path = temp_root / "game_packed.pxp";
    fs::create_directories(game_dir / "Data");
    fs::create_directories(save_dir_loose);
    fs::create_directories(save_dir_pxp);

    // .bin stays uncompressed, so the packed run uses positioned reads.
    write_text_file(game_dir / "Data" / "range.bin",
                    std::string(8191, 'A') + "BCDEF" + std::string(60000, 'G') + "XYZ");
    write_text_file(game_dir / "Game.ini",
                    "[Game]\n"
                    "Title=SyntheticE2E\n"
                    "Scripts=Data\\Scripts.rxdata\n");
    write_text_file(game_dir / "mkxp.json",
                    "{\n"
                    "  // Synthetic test config\n"
                    "  \"rgssVersion\": 1,\n"
                    "  \"defScreenW\": 640,\n"
                    "  \"defScreenH\": 480,\n"
                    "  \"customKey\": \"pxp-e2e\"\n"
                    "}\n");

    // A single 1 MiB page and a wide strip with a partial last page.
    write_synthetic_tileset(game_dir / "Graphics" / "Tilesets" / "test_tiles.png", 256, 1024);
    write_synthetic_tileset(game_dir / "Graphics" / "Tilesets" / "strip.png", 1100, 128);
    write_synthetic_sprite(game_dir / "Graphics" / "Characters" / "hero.png");
    write_synthetic_windowskin(game_dir / "Graphics" / "Windowskins" / "skin.png");
    write_synthetic_wav(game_dir / "Audio" / "BGM" / "theme.wav");

    // Incompressible 80 KiB binary payload stays CompressionType::None inside .pxp
    // so File.open exercises direct_pxp streaming and the 16 KiB read-ahead buffer.
    {
        std::vector<std::uint8_t> stream_bytes(80U * 1024U);
        std::uint32_t state = 0x12345678U;
        for (auto& b : stream_bytes) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            b = static_cast<std::uint8_t>(state & 0xFFU);
        }
        std::ofstream ofs(game_dir / "Data" / "stream_test.bin", std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(stream_bytes.data()),
                  static_cast<std::streamsize>(stream_bytes.size()));
    }

    // Multi-byte separator fixture with CRLF straddling the 256-byte chunk boundary.
    {
        std::string gets_data(255, 'A');
        gets_data += "\r\nBETA::GAMMA::LINE4\r\n\n\nPARA1\n\nEND";
        write_text_file(game_dir / "Data" / "gets_test.txt", gets_data);
    }

    pocketxp::ruby::CRubyVm vm;
    char arg0[] = "test_ruby_rgss_e2e";
    char* vm_argv[2] = {arg0, nullptr};
    CHECK(vm.init(1, vm_argv), "CRubyVm::init");
    CHECK(build_scripts_rxdata(vm, game_dir / "Data" / "Scripts.rxdata"), "build Scripts.rxdata");
    {
        const std::string mpath = (game_dir / "Data" / "stream_marshal.rxdata").string();
        const std::string mscript =
            "File.binwrite('" + mpath +
            "', Marshal.dump({ 'tag' => 'pxp-stream', 'items' => (1..16).map { |i| i * 3 } }))";
        CHECK(vm.eval(mscript, "(build_stream_marshal)", 1).ok, "build stream_marshal.rxdata");

        const std::string dpath = (game_dir / "Data" / "deep_nested.rxdata").string();
        const std::string dscript =
            "s1 = \"pidi\\xC3\\xB3\".dup.force_encoding(Encoding::ASCII_8BIT); "
            "s2 = \"ni\\xC3\\xB1o!\".dup.force_encoding(Encoding::ASCII_8BIT); "
            "inner = s2; 149.times { inner = [inner] }; "
            "File.binwrite('" + dpath + "', Marshal.dump([s1, inner]))";
        CHECK(vm.eval(dscript, "(build_deep_nested)", 1).ok, "build deep_nested.rxdata");
    }

    // 1. Run from loose game directory.
    run_game_e2e(vm, "loose", game_dir, save_dir_loose, false);

    // 1b. Tolerant game path resolution: padding/quotes, shell newlines,
    // and case-insensitive paths (Windows-authored paths on a case-sensitive FS).
    check_game_path_resolution(vm, "padded-quoted-dir",
                               "  \"" + game_dir.string() + "\"\r\n");
    check_game_path_resolution(vm, "case-insensitive-dir",
                               uppercase_leaf(game_dir).string());
    check_game_path_resolution(vm, "trailing-newline-dir",
                               game_dir.string() + "\n");

    // 2. Pack into .pxp v1 archive (TEX_PICA + AUD_ADPCM) and run identically!
    pxp_pack::PackOptions pack_opts;
    pack_opts.input_path = game_dir.string();
    pack_opts.output_path = pxp_path.string();
    pack_opts.tex_format = pxp_pack::TexFormatOption::Rgba8888;
    pack_opts.audio_mode = pxp_pack::AudioModeOption::Adpcm;
    pack_opts.compress_raw = pxp_pack::CompressionType::Lz4;
    pxp_pack::PackStats stats{};
    std::string pack_err;
    CHECK(pxp_pack::pack_to_pxp(pack_opts, stats, &pack_err), "pxp_pack::pack_to_pxp");
    if (!pack_err.empty()) {
        std::fprintf(stderr, "pack_err: %s\n", pack_err.c_str());
    }
    CHECK(stats.tex_count >= 3, "packed at least 3 TEX_PICA textures");
    CHECK(stats.aud_adpcm_count >= 1, "packed at least 1 AUD_ADPCM stream");

    run_game_e2e(vm, "pxp", pxp_path, save_dir_pxp, true);

    // 2b. Tolerant .pxp path resolution: omitted extension, quotes/whitespace,
    // and directory/file casing differences.
    const fs::path pxp_no_ext = temp_root / "game_packed";
    check_game_path_resolution(vm, "pxp-omitted-extension", pxp_no_ext.string());
    check_game_path_resolution(vm, "pxp-padded-quoted",
                               " \"" + pxp_path.string() + "\" \n");
    check_game_path_resolution(vm, "pxp-case-insensitive",
                               uppercase_leaf(pxp_path).string());

    // 2c. Verify Ruby-overridden Graphics.width / Graphics.height syncs the backing
    // framebuffer once on first Graphics.update without explicit resize_screen.
    {
        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.virtual_width = 640;
        opts.virtual_height = 480;
        opts.max_frames = 5;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "screen-sync: engine.init");
        const auto ev = engine.eval(R"RUBY(
          module Graphics
            class << self
              alias __pxp_test_orig_width width
              alias __pxp_test_orig_height height
              def width; 512; end
              def height; 384; end
            end
          end
          begin
            Graphics.update
            snap = Graphics.snap_to_bitmap
            raise "expected 512x384 snap, got #{snap.width}x#{snap.height}" unless snap.width == 512 && snap.height == 384
            snap.dispose
          ensure
            module Graphics
              class << self
                alias width __pxp_test_orig_width
                alias height __pxp_test_orig_height
                remove_method :__pxp_test_orig_width, :__pxp_test_orig_height
              end
            end
          end
          true
        )RUBY", "(screen_sync)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (screen-sync): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "screen-sync: overridden Graphics.width/height resized framebuffer to 512x384");
        engine.shutdown();
    }

    // 2d. Verify Graphics.snap_to_bitmap called BEFORE Graphics.update also syncs
    // Ruby-overridden Graphics.width / Graphics.height.
    {
        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.virtual_width = 640;
        opts.virtual_height = 480;
        opts.max_frames = 5;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "snap-sync: engine.init");
        const auto ev = engine.eval(R"RUBY(
          module Graphics
            class << self
              alias __pxp_test_orig_width width
              alias __pxp_test_orig_height height
              def width; 512; end
              def height; 384; end
            end
          end
          begin
            snap = Graphics.snap_to_bitmap
            raise "expected 512x384 snap before update, got #{snap.width}x#{snap.height}" unless snap.width == 512 && snap.height == 384
            snap.dispose
          ensure
            module Graphics
              class << self
                alias width __pxp_test_orig_width
                alias height __pxp_test_orig_height
                remove_method :__pxp_test_orig_width, :__pxp_test_orig_height
              end
            end
          end
          true
        )RUBY", "(snap_sync)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (snap-sync): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "snap-sync: Graphics.snap_to_bitmap before update resized framebuffer to 512x384");
        engine.shutdown();
    }

    // 2e. Verify Tilemap#flash_data and Sprite#pattern rendering from Ruby.
    {
        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.virtual_width = 160;
        opts.virtual_height = 128;
        opts.max_frames = 40;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "flash-pattern: engine.init");
        const auto ev = engine.eval(R"RUBY(
          tileset = Bitmap.new(256, 32)
          tileset.fill_rect(0, 0, 32, 32, Color.new(0, 0, 0, 255))
          map_data = Table.new(4, 2, 1)
          (0...4).each { |x| map_data[x, 0, 0] = 384 }
          flash_data = Table.new(4, 2)
          flash_data[0, 0] = 0x0F00
          flash_data[1, 0] = 0x0000

          tm = Tilemap.new
          tm.tileset = tileset
          tm.map_data = map_data
          tm.flash_data = flash_data

          base = Bitmap.new(32, 32)
          base.fill_rect(0, 0, 32, 32, Color.new(16, 16, 16, 255))
          pat = Bitmap.new(8, 8)
          pat.fill_rect(0, 0, 4, 8, Color.new(255, 0, 0, 255))
          pat.fill_rect(4, 0, 4, 8, Color.new(0, 0, 255, 255))

          sp = Sprite.new
          sp.bitmap = base
          sp.x = 100
          sp.y = 40
          sp.pattern = pat
          sp.pattern_tile = true
          sp.pattern_scroll_x = 0

          Graphics.update
          s1 = Graphics.snap_to_bitmap
          f_red = s1.get_pixel(16, 16)
          f_zero = s1.get_pixel(48, 16)
          raise "flash_data red expected, got #{f_red.red},#{f_red.green},#{f_red.blue}" unless f_red.red > 80 && f_red.green < 5 && f_red.blue < 5
          raise "flash_data zero cell expected dark, got #{f_zero.red},#{f_zero.green},#{f_zero.blue}" unless f_zero.red < 5 && f_zero.green < 5 && f_zero.blue < 5

          p_l = s1.get_pixel(101, 50)
          p_r = s1.get_pixel(105, 50)
          p_out_l = s1.get_pixel(99, 50)
          p_out_r = s1.get_pixel(132, 50)
          raise "pattern tiled left expected red" unless p_l.red > 240 && p_l.blue < 10
          raise "pattern tiled right expected blue" unless p_r.blue > 240 && p_r.red < 10
          raise "pattern bled outside sprite bounds" unless p_out_l.red == 0 && p_out_l.blue == 0 && p_out_r.red == 0 && p_out_r.blue == 0
          s1.dispose

          sp.pattern_scroll_x = 4
          15.times { Graphics.update } # flash_frame advances from 1 -> 16 (trough)
          s2 = Graphics.snap_to_bitmap
          f_trough = s2.get_pixel(16, 16)
          raise "flash_data did not pulse down (#{f_trough.red} vs #{f_red.red})" unless f_trough.red < f_red.red && f_trough.red >= 24
          raise "pattern scroll flip failed" unless s2.get_pixel(101, 50).blue > 240 && s2.get_pixel(105, 50).red > 240
          s2.dispose

          sp.pattern_tile = false
          sp.pattern_scroll_x = 0
          Graphics.update
          s3 = Graphics.snap_to_bitmap
          raise "pattern stretched left half failed" unless s3.get_pixel(113, 50).red > 240
          raise "pattern stretched right half failed" unless s3.get_pixel(125, 50).blue > 240
          s3.dispose

          sp.dispose
          tm.dispose
          base.dispose
          pat.dispose
          tileset.dispose
          true
        )RUBY", "(flash_pattern)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (flash-pattern): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "flash-pattern: Ruby Tilemap#flash_data and Sprite#pattern rendered properly");
        engine.shutdown();
    }

    // 2f. Verify save_data -> EngineRuntime shutdown -> fresh EngineRuntime restart -> load_data.
    {
        const fs::path save_dir_persist = temp_root / "saves_persist";
        fs::create_directories(save_dir_persist);

        // Session 1: write save file and shut down runtime completely.
        {
            pocketxp::platform::host::GraphicsHeadlessBackend gfx;
            pocketxp::host::AudioHeadless audio;
            pocketxp::host::InputHeadless input;
            pocketxp::ruby::EngineOptions opts;
            opts.save_dir = save_dir_persist.string();
            opts.max_frames = 5;
            pocketxp::ruby::EngineRuntime engine1(gfx, audio, input, std::move(opts));
            std::string init_err;
            CHECK(engine1.init(vm, &init_err), "save-persist session1: engine.init");
            const auto ev = engine1.eval(R"RUBY(
              tbl = Table.new(3, 2)
              tbl[2, 1] = -42
              payload = {
                'level' => 42,
                'name' => 'SyntheticHero',
                'rect' => Rect.new(5, 6, 7, 8),
                'color' => Color.new(11, 22, 33, 244),
                'tone' => Tone.new(-10, 20, -30, 40),
                'table' => tbl,
                'legacy_utf8' => "caf\xC3\xA9".dup.force_encoding(Encoding::ASCII_8BIT)
              }
              save_data(payload, 'persist.rxdata')
              true
            )RUBY", "(save_persist_write)", 1);
            if (!ev.ok) {
                std::fprintf(stderr, "FAIL (save-persist write): %s: %s\n",
                             ev.error_class.c_str(), ev.error_message.c_str());
            }
            CHECK(ev.ok, "save-persist session1: save_data succeeded");
            engine1.shutdown();
        }

        // Session 2: fresh EngineRuntime reads back saved file from save_dir.
        {
            pocketxp::platform::host::GraphicsHeadlessBackend gfx;
            pocketxp::host::AudioHeadless audio;
            pocketxp::host::InputHeadless input;
            pocketxp::ruby::EngineOptions opts;
            opts.save_dir = save_dir_persist.string();
            opts.max_frames = 5;
            pocketxp::ruby::EngineRuntime engine2(gfx, audio, input, std::move(opts));
            std::string init_err;
            CHECK(engine2.init(vm, &init_err), "save-persist session2: engine.init");
            const auto ev = engine2.eval(R"RUBY(
              loaded = load_data('persist.rxdata')
              raise 'level mismatch' unless loaded['level'] == 42
              raise 'name mismatch' unless loaded['name'] == 'SyntheticHero'
              raise 'rect mismatch' unless loaded['rect'] == Rect.new(5, 6, 7, 8)
              raise 'color mismatch' unless loaded['color'] == Color.new(11, 22, 33, 244)
              raise 'tone mismatch' unless loaded['tone'] == Tone.new(-10, 20, -30, 40)
              t = loaded['table']
              raise 'table mismatch' unless t.xsize == 3 && t.ysize == 2 && t[2, 1] == -42
              s = loaded['legacy_utf8']
              raise 'utf8 retag mismatch' unless s.encoding == Encoding::UTF_8 && s.scan(/./m).length == 4
              true
            )RUBY", "(save_persist_read)", 1);
            if (!ev.ok) {
                std::fprintf(stderr, "FAIL (save-persist read): %s: %s\n",
                             ev.error_class.c_str(), ev.error_message.c_str());
            }
            CHECK(ev.ok, "save-persist session2: load_data restored objects after restart");
            engine2.shutdown();
        }
    }

    // 2g. Verify save_dir auto-creation, System/MKXP.data_directory, Win32
    // SHGetKnownFolderPath/SHGetFolderPathA/W round-trip, File.open save/load,
    // and queued Input.gets text delivery.
    {
        const fs::path nested_save_dir = temp_root / "nested_save" / "slot_a";
        fs::remove_all(temp_root / "nested_save", ec);
        CHECK(!fs::exists(nested_save_dir), "save-dir-win32: dir initially absent");

        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.save_dir = nested_save_dir.string() + "/";
        opts.max_frames = 5;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "save-dir-win32: engine.init");
        CHECK(fs::is_directory(nested_save_dir), "save-dir-win32: init created nested save_dir");
        engine.push_text_input("QueuedHero");

        const auto ev = engine.eval(R"RUBY(
          expected = System.data_directory
          raise "trailing slash not normalized: #{expected}" if expected.end_with?('/')
          raise 'MKXP.data_directory mismatch' unless MKXP.data_directory == expected
          raise 'File.directory?(System.data_directory) false' unless File.directory?(expected)

          # Win32 SHGetFolderPathA
          buf_a = "\0" * 260
          sh_get_a = Win32API.new('shell32.dll', 'SHGetFolderPathA', 'llllp', 'i')
          raise 'SHGetFolderPathA failed' unless sh_get_a.call(0, 0, 0, 0, buf_a) == 0
          got_a = buf_a.split("\0", 2)[0]
          raise "SHGetFolderPathA mismatch: #{got_a.inspect}" unless got_a == expected

          # Win32 SHGetFolderPathW
          buf_w = "\0" * 520
          sh_get_w = Win32API.new('shell32.dll', 'SHGetFolderPathW', 'llllp', 'i')
          raise 'SHGetFolderPathW failed' unless sh_get_w.call(0, 0, 0, 0, buf_w) == 0
          got_w = buf_w.unpack('v*').take_while { |u| u != 0 }.pack('U*')
          raise "SHGetFolderPathW mismatch: #{got_w.inspect}" unless got_w == expected

          # Win32 SHGetKnownFolderPath + RtlMoveMemory + CoTaskMemFree
          sh_known = Win32API.new('shell32.dll', 'SHGetKnownFolderPath', 'pllp', 'i')
          rtl_move = Win32API.new('kernel32', 'RtlMoveMemory', 'pii', 'i')
          co_free = Win32API.new('ole32.dll', 'CoTaskMemFree', 'i', '')
          guid = [0x4c5c32ff, 0xbb9d, 0x43b0, 0xb5, 0xb4, 0x2d, 0x72, 0xe5, 0x4e, 0xaa, 0xa4].pack('VvvC*')
          ptr_buf = "\0" * 4
          raise 'SHGetKnownFolderPath failed' unless sh_known.call(guid, 0, 0, ptr_buf) == 0
          addr = ptr_buf.unpack('V')[0]
          raise 'SHGetKnownFolderPath returned null handle' if addr == 0
          units = []
          off = 0
          loop do
            word = "\0\0"
            rtl_move.call(word, addr + off, 2)
            cp = word.unpack('v')[0]
            break if cp == 0
            units << cp
            off += 2
            raise 'unterminated wide string' if off > 2048
          end
          co_free.call(addr)
          got_known = units.pack('U*')
          raise "SHGetKnownFolderPath mismatch: #{got_known.inspect} != #{expected.inspect}" unless got_known == expected

          # Real File.open round-trip into resolved save directory
          slot_path = File.join(got_known, 'slot.rxdata')
          File.open(slot_path, 'wb') { |f| Marshal.dump({ 'ok' => true, 'steps' => 7 }, f) }
          loaded = nil
          File.open(slot_path, 'rb') { |f| loaded = Marshal.load(f) }
          raise 'File.open round-trip mismatch' unless loaded == { 'ok' => true, 'steps' => 7 }

          # Input.gets receives pushed text queue entry
          raise 'Input.gets mismatch' unless Input.gets == 'QueuedHero'

          # save_data / load_data round-trip inside save_dir
          save_data({ 'flag' => 99 }, 'save_api.rxdata')
          raise 'save_api.rxdata missing in save_dir' unless File.file?(File.join(expected, 'save_api.rxdata'))
          raise 'load_data mismatch' unless load_data('save_api.rxdata') == { 'flag' => 99 }
          true
        )RUBY", "(save_dir_win32)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (save-dir-win32): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "save-dir-win32: save_dir resolution and Win32 known-folder round-trip passed");
        CHECK(fs::is_regular_file(nested_save_dir / "slot.rxdata"),
              "save-dir-win32: slot.rxdata created inside save_dir");
        CHECK(fs::is_regular_file(nested_save_dir / "save_api.rxdata"),
              "save-dir-win32: save_api.rxdata created inside save_dir");
        engine.shutdown();
    }

    // 2h. Verify archive-mode relative save overlay (Dir.mkdir, File.open, File.exist?,
    // File.rename, File.delete), VfsReadStream#each_byte/readbyte/each_line/readline/readlines,
    // Kernel.respond_to? for top-level defs, top-level proc { return }, and Sprite#bitmap= src_rect.
    {
        const fs::path overlay_save_dir = temp_root / "archive_overlay_save";
        fs::remove_all(overlay_save_dir, ec);
        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.game_path = pxp_path.string();
        opts.save_dir = overlay_save_dir.string();
        opts.max_frames = 5;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "archive-overlay: engine.init");
        const auto ev = engine.eval(R"RUBY(
          raise 'expected archive_mode?' unless PocketXP::Vfs.archive_mode?
          raise 'Dir.exist? VFS Data false' unless Dir.exist?('Data')
          raise 'Dir.exist? missing VFS dir true' if Dir.exist?('NoSuchVirtualDir')
          raise 'overlay accepted NUL' unless PocketXP::Vfs.save_overlay_path("a\0b").nil?
          raise 'overlay accepted traversal' unless PocketXP::Vfs.save_overlay_path('../escape.txt').nil?
          Dir.mkdir('Data/Savestates')
          raise 'Dir.exist? overlay false' unless Dir.exist?('Data/Savestates')
          raise 'FileTest.exist? overlay false' unless FileTest.exist?('Data/Savestates')
          File.open('Data/Savestates/s1.rxdata', 'wb') { |f| Marshal.dump([1, 2, 3], f) }
          raise 'File.exist? written file false' unless File.exist?('Data/Savestates/s1.rxdata')
          data = File.open('Data/Savestates/s1.rxdata', 'rb') { |f| Marshal.load(f) }
          raise 'overlay read mismatch' unless data == [1, 2, 3]
          File.rename('Data/Savestates/s1.rxdata', 'Data/Savestates/s2.rxdata')
          raise 'renamed file missing' unless File.exist?('Data/Savestates/s2.rxdata')
          raise 'old file still exists' if File.exist?('Data/Savestates/s1.rxdata')
          File.delete('Data/Savestates/s2.rxdata')
          raise 'deleted file still exists' if File.exist?('Data/Savestates/s2.rxdata')
          File.open('Data/Savestates/s3.rxdata', 'wb') { |f| f.write('ok') }
          File.unlink('Data/Savestates/s3.rxdata')
          raise 'unlinked file still exists' if File.exist?('Data/Savestates/s3.rxdata')

          # VfsReadStream enumeration & line helpers
          PocketXP::VfsReadStream.open('Data/gets_test.txt', 'rb') do |io|
            bytes = io.each_byte.to_a
            raise 'each_byte empty' if bytes.empty?
            io.rewind
            b0 = io.readbyte
            raise 'readbyte mismatch' unless b0 == bytes[0]
            io.rewind
            all_lines = io.readlines
            io.rewind
            iter_lines = []
            io.each_line { |l| iter_lines << l }
            raise 'each_line mismatch' unless iter_lines == all_lines && !all_lines.empty?
            io.rewind
            first = io.readline
            raise 'readline mismatch' unless first == all_lines[0]
          end

          # Kernel.respond_to? sees top-level def (Ruby 1.8 compatibility)
          def __pxp_test_toplevel_helper; 123; end
          raise 'Kernel.respond_to? missed top-level def' unless Kernel.respond_to?('__pxp_test_toplevel_helper')
          raise 'Kernel.respond_to? false positive' if Kernel.respond_to?('__pxp_definitely_missing_xyz')

          # Reassigning the same Bitmap preserves Sprite#src_rect
          b1 = Bitmap.new(64, 64)
          b2 = Bitmap.new(32, 32)
          sp = Sprite.new
          sp.bitmap = b1
          sp.src_rect = Rect.new(0, 0, 16, 16)
          sp.bitmap = b1
          raise 'same bitmap reset src_rect' unless sp.src_rect.width == 16 && sp.src_rect.height == 16
          sp.bitmap = b2
          raise 'different bitmap kept old src_rect' unless sp.src_rect.width == 32 && sp.src_rect.height == 32
          sp.dispose
          b1.dispose
          b2.dispose
          true
        )RUBY", "(archive_overlay)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (archive-overlay): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "archive-overlay: overlay I/O, VfsReadStream#each_byte/lines, Kernel.respond_to?, Sprite#bitmap= passed");
        CHECK(fs::is_directory(overlay_save_dir / "Data" / "Savestates"),
              "archive-overlay: directory created inside save_dir");
        CHECK(!fs::exists("Data/Savestates"),
              "archive-overlay: did not pollute process cwd");
        engine.shutdown();
    }

    // 2i. Verify EngineRuntime::boot_and_run_scripts pre-pass rewrites top-level proc { return }.
    {
        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.save_dir = (temp_root / "proc_return_save").string();
        opts.max_frames = 5;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "proc-return: engine.init");
        pocketxp::compat::RewriteOptions r_opts;
        r_opts.rewrite_header_colons = false;
        r_opts.rewrite_block_ivars = false;
        r_opts.warn_legacy_string_index = false;
        r_opts.rewrite_toplevel_proc_return = true;
        pocketxp::compat::Ruby18Rewriter rw(r_opts);
        const auto rewritten = rw.rewrite(
            "if true\n  $pxp_proc_res = proc { return 77 }.call\nend\n");
        CHECK(rewritten.modified, "proc-return: rewriter modified top-level proc { return }");
        const auto ev = engine.eval(
            rewritten.code + "raise 'unexpected result' unless $pxp_proc_res == 77\ntrue",
            "(proc_return)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (proc-return): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "proc-return: rewritten top-level proc { return } returned cleanly");
        engine.shutdown();
    }

    // 2j. Verify Ruby atomic save protection (.tmp staging, .bak1..3 rolling backups, crash safety).
    {
        const fs::path atomic_save_dir = temp_root / "atomic_ruby_saves";
        fs::remove_all(atomic_save_dir, ec);
        fs::create_directories(atomic_save_dir, ec);

        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.game_path = pxp_path.string();
        opts.save_dir = atomic_save_dir.string();
        opts.max_frames = 5;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "atomic-save-e2e: engine.init");
        const auto ev = engine.eval(R"RUBY(
          save_dir = System.data_directory
          # 1. save_data rotates .bak1..3 atomically
          save_data({ step: 1 }, 'SlotA.rxdata')
          save_data({ step: 2 }, 'SlotA.rxdata')
          save_data({ step: 3 }, 'SlotA.rxdata')
          save_data({ step: 4 }, 'SlotA.rxdata')
          raise 'save_data live mismatch' unless load_data('SlotA.rxdata')[:step] == 4
          slot_a = "#{save_dir}/SlotA.rxdata"
          raise 'missing bak1' unless File.exist?("#{slot_a}.bak1")
          raise 'missing bak2' unless File.exist?("#{slot_a}.bak2")
          raise 'missing bak3' unless File.exist?("#{slot_a}.bak3")
          raise 'leftover tmp' if File.exist?("#{slot_a}.tmp")
          raise 'bak1 content mismatch' unless Marshal.load(File.binread("#{slot_a}.bak1"))[:step] == 3
          raise 'bak2 content mismatch' unless Marshal.load(File.binread("#{slot_a}.bak2"))[:step] == 2
          raise 'bak3 content mismatch' unless Marshal.load(File.binread("#{slot_a}.bak3"))[:step] == 1

          # 2. File.open block form + mid-write exception leaves previous save untouched
          slot_b = "#{save_dir}/SlotB.rxdata"
          File.open(slot_b, 'wb') { |f| f.write('GOOD_V1') }
          File.open(slot_b, 'wb') { |f| f.write('GOOD_V2') }
          begin
            File.open(slot_b, 'wb') do |f|
              f.write('PARTIAL_CORRUPT')
              raise 'simulated power loss'
            end
          rescue RuntimeError
          end
          raise 'crash corrupted live save' unless File.binread(slot_b) == 'GOOD_V2'
          raise 'crash corrupted bak1' unless File.binread("#{slot_b}.bak1") == 'GOOD_V1'
          raise 'crash left tmp behind' if File.exist?("#{slot_b}.tmp")

          # 3. File.open non-block form commits on close, and File.binwrite rotates cleanly
          f = File.open(slot_b, 'wb')
          f.write('GOOD_V3')
          # Before close, live file is still GOOD_V2!
          raise 'non-block write leaked before close' unless File.binread(slot_b) == 'GOOD_V2'
          f.close
          raise 'non-block close did not commit' unless File.binread(slot_b) == 'GOOD_V3'
          raise 'non-block close did not rotate bak1' unless File.binread("#{slot_b}.bak1") == 'GOOD_V2'

          File.binwrite(slot_b, 'GOOD_V4')
          raise 'binwrite live mismatch' unless File.binread(slot_b) == 'GOOD_V4'
          raise 'binwrite bak1 mismatch' unless File.binread("#{slot_b}.bak1") == 'GOOD_V3'
          raise 'binwrite bak2 mismatch' unless File.binread("#{slot_b}.bak2") == 'GOOD_V2'
          raise 'binwrite bak3 mismatch' unless File.binread("#{slot_b}.bak3") == 'GOOD_V1'

          # 4. Restore latest backup cleanly
          File.delete(slot_b)
          raise 'restore failed' unless PocketXP::Vfs.restore_latest_backup(slot_b)
          raise 'restored content mismatch' unless File.binread(slot_b) == 'GOOD_V3'
          true
        )RUBY", "(atomic_save_e2e)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (atomic-save-e2e): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "atomic-save-e2e: Ruby atomic saves, .bak1..3 rotation, crash safety & restore passed");
        engine.shutdown();
    }

    // 2k. Verify PocketXP::Autosave (RGSS1 overworld-idle guard, default atomic Autosave.rxdata,
    //     custom callback + error rescue, HUD badge telemetry, and periodic advance_frame() trigger).
    {
        const fs::path auto_save_dir = temp_root / "autosave_e2e";
        fs::remove_all(auto_save_dir, ec);
        fs::create_directories(auto_save_dir, ec);

        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.game_path = pxp_path.string();
        opts.save_dir = auto_save_dir.string();
        opts.autosave_interval_minutes = 5;
        opts.max_frames = 30;
        pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
        std::string init_err;
        CHECK(engine.init(vm, &init_err), "autosave-e2e: engine.init");
        CHECK(engine.autosave_interval_minutes() == 5, "autosave-e2e: initial interval_minutes");
        CHECK(!engine.autosave_badge_active(), "autosave-e2e: badge initially inactive");

        const auto ev = engine.eval(R"RUBY(
          raise 'interval mismatch' unless PocketXP::Autosave.interval_minutes == 5
          raise 'initial last_saved_at not nil' unless PocketXP::Autosave.last_saved_at.nil?
          raise 'initial badge active' if PocketXP::Autosave.badge_active?

          # Minimal generic RGSS1 scene/global stubs
          class Scene_Map; end unless defined?(Scene_Map)
          class Scene_Menu; end unless defined?(Scene_Menu)
          FakeInterp = Struct.new(:is_running) { def running?; is_running; end }
          FakePlayer = Struct.new(:is_moving) { def moving?; is_moving; end }
          FakeSystem = Struct.new(:save_disabled, :map_interpreter)
          FakeMap    = Struct.new(:interpreter)
          FakeTemp   = Struct.new(:message_window_showing, :in_battle, :battle_calling,
                                  :menu_calling, :save_calling, :shop_calling,
                                  :name_calling, :to_title, :gameover, :player_transferring)

          $scene = nil
          raise 'nil scene unsafe' if PocketXP::Autosave.safe_to_save?

          $scene = Scene_Menu.new
          raise 'Scene_Menu unsafe' if PocketXP::Autosave.safe_to_save?

          $scene = Scene_Map.new
          $game_player = FakePlayer.new(false)
          $game_system = FakeSystem.new(false, FakeInterp.new(false))
          $game_map    = FakeMap.new(FakeInterp.new(false))
          $game_temp   = FakeTemp.new(false, false, false, false, false, false, false, false, false, false)
          $game_switches = { 1 => true }
          $game_variables = { 1 => 42 }
          $game_self_switches = {}
          $game_screen = nil
          $game_actors = []
          $game_party = nil
          $game_troop = nil

          raise 'idle Scene_Map should be safe' unless PocketXP::Autosave.safe_to_save?

          # Verify every busy condition blocks safe_to_save?
          $game_player.is_moving = true
          raise 'moving player unsafe' if PocketXP::Autosave.safe_to_save?
          $game_player.is_moving = false

          $game_system.save_disabled = true
          raise 'save_disabled unsafe' if PocketXP::Autosave.safe_to_save?
          $game_system.save_disabled = false

          $game_system.map_interpreter.is_running = true
          raise 'map_interpreter running unsafe' if PocketXP::Autosave.safe_to_save?
          $game_system.map_interpreter.is_running = false

          $game_map.interpreter.is_running = true
          raise 'game_map interpreter unsafe' if PocketXP::Autosave.safe_to_save?
          $game_map.interpreter.is_running = false

          $game_temp.message_window_showing = true
          raise 'message_window_showing unsafe' if PocketXP::Autosave.safe_to_save?
          $game_temp.message_window_showing = false

          $game_temp.in_battle = true
          raise 'in_battle unsafe' if PocketXP::Autosave.safe_to_save?
          $game_temp.in_battle = false

          $game_temp.menu_calling = true
          raise 'menu_calling unsafe' if PocketXP::Autosave.safe_to_save?
          $game_temp.menu_calling = false

          $game_temp.player_transferring = true
          raise 'player_transferring unsafe' if PocketXP::Autosave.safe_to_save?
          $game_temp.player_transferring = false

          Graphics.freeze
          raise 'Graphics.freeze unsafe' if PocketXP::Autosave.safe_to_save?
          Graphics.transition(0)
          raise 'post-transition should be safe' unless PocketXP::Autosave.safe_to_save?

          # Default RGSS1 atomic Autosave.rxdata + .bak1..3 rolling backups
          save_dir = System.data_directory
          auto_path = File.join(save_dir, 'Autosave.rxdata')
          4.times do |i|
            $game_variables[1] = 100 + i
            raise "default trigger #{i} failed" unless PocketXP::Autosave.trigger_now
          end
          raise 'Autosave.rxdata missing' unless File.exist?(auto_path)
          raise 'Autosave bak1 missing' unless File.exist?("#{auto_path}.bak1")
          raise 'Autosave bak2 missing' unless File.exist?("#{auto_path}.bak2")
          raise 'Autosave bak3 missing' unless File.exist?("#{auto_path}.bak3")
          raise 'Autosave tmp leftover' if File.exist?("#{auto_path}.tmp")
          raise 'last_saved_at missing' unless PocketXP::Autosave.last_saved_at.is_a?(Time)
          raise 'badge should be active' unless PocketXP::Autosave.badge_active?

          # Custom callback + exception rescue
          PocketXP::Autosave.register { raise 'callback failure' }
          raise 'failing callback should return false' if PocketXP::Autosave.trigger_now(true)

          $pxp_auto_cb_count = 0
          PocketXP::Autosave.register do
            $pxp_auto_cb_count += 1
            true
          end

          # Periodic advance_frame() polling: defers while busy, fires once idle
          PocketXP::Autosave.interval_seconds = 0.005
          $game_temp.message_window_showing = true
          sleep(0.015)
          Graphics.update
          Graphics.update
          raise 'autosave fired while message showing' unless $pxp_auto_cb_count == 0

          $game_temp.message_window_showing = false
          sleep(0.015)
          Graphics.update
          raise "periodic autosave did not fire (#{$pxp_auto_cb_count})" unless $pxp_auto_cb_count >= 1

          PocketXP::Autosave.clear_callback
          $scene = nil
          $game_player = nil
          $game_system = nil
          $game_map = nil
          $game_temp = nil
          true
        )RUBY", "(autosave_e2e)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "FAIL (autosave-e2e): %s: %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
        }
        CHECK(ev.ok, "autosave-e2e: safe_to_save?, atomic Autosave.rxdata, callback & periodic polling passed");
        CHECK(engine.autosave_badge_active(), "autosave-e2e: C++ autosave_badge_active() is true");
        CHECK(engine.last_autosave_epoch_s() > 0, "autosave-e2e: C++ last_autosave_epoch_s() updated");
        engine.shutdown();
    }

    // 2l. Verify opt-in drop-in SD Ruby plugins (<save_root>/../plugins/*.rb and plugins/<slug>/*.rb),
    //     sorted load order before Main, and safe error rescue for bad plugins.
    {
        const fs::path plug_root = temp_root / "plugin_e2e";
        const fs::path plug_game_dir = plug_root / "game";
        const fs::path plug_save_dir = plug_root / "sd" / "saves" / "demo_slug";
        const fs::path plug_global_dir = plug_root / "sd" / "plugins";
        const fs::path plug_slug_dir = plug_global_dir / "demo_slug";
        fs::remove_all(plug_root, ec);
        fs::create_directories(plug_game_dir / "Data", ec);
        fs::create_directories(plug_save_dir, ec);
        fs::create_directories(plug_slug_dir, ec);

        // Minimal Game.ini + Scripts.rxdata ([GameClasses, Main]).
        {
            std::ofstream ini(plug_game_dir / "Game.ini", std::ios::binary);
            ini << "[Game]\nTitle=PluginTest\nScripts=Data\\Scripts.rxdata\n";
        }
        const std::string scripts_out = (plug_game_dir / "Data" / "Scripts.rxdata").string();
        {
            const std::string build_rb =
                "require 'zlib'\n"
                "s1 = \"class DemoPluginHostClass; def self.tag; :ready; end; end\\n$pxp_plug_log = [:classes]\\n\"\n"
                "s2 = \"$pxp_plug_log << :main\\n2.times { Graphics.update }\\n\"\n"
                "arr = [[1, 'GameClasses', Zlib::Deflate.deflate(s1)], [2, 'Main', Zlib::Deflate.deflate(s2)]]\n"
                "blob = Marshal.dump(arr)\n"
                "out_path = '" + scripts_out + "'\n"
                "if File.respond_to?(:__pxp_orig_open)\n"
                "  File.__pxp_orig_open(out_path, 'wb') { |f| f.write(blob) }\n"
                "else\n"
                "  File.binwrite(out_path, blob)\n"
                "end\n";
            const auto bres = vm.eval(build_rb, "(build_plug_scripts)", 1);
            if (!bres.ok) {
                std::fprintf(stderr, "FAIL (build_plug_scripts): %s: %s\n",
                             bres.error_class.c_str(), bres.error_message.c_str());
            }
            CHECK(bres.ok, "plugins-e2e: built synthetic Scripts.rxdata");
        }

        // Drop-in plugins: 1 good global, 1 syntax error, 1 runtime error, 1 good per-game.
        {
            std::ofstream f(plug_global_dir / "01_global_ok.rb", std::ios::binary);
            f << "$pxp_plug_log << [:global, DemoPluginHostClass.tag]\n";
        }
        {
            std::ofstream f(plug_global_dir / "02_bad_syntax.rb", std::ios::binary);
            f << "def broken_plugin(\n";
        }
        {
            std::ofstream f(plug_global_dir / "03_bad_runtime.rb", std::ios::binary);
            f << "raise 'deliberate plugin failure'\n";
        }
        {
            std::ofstream f(plug_slug_dir / "01_game_ok.rb", std::ios::binary);
            f << "$pxp_plug_log << :per_game\n";
        }

        // Case A: enable_plugins = false -> plugins MUST NOT load.
        {
            pocketxp::platform::host::GraphicsHeadlessBackend gfx;
            pocketxp::host::AudioHeadless audio;
            pocketxp::host::InputHeadless input;
            pocketxp::ruby::EngineOptions opts;
            opts.game_path = plug_game_dir.string();
            opts.save_dir = plug_save_dir.string();
            opts.enable_plugins = false;
            opts.max_frames = 10;
            pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
            std::string init_err;
            CHECK(engine.init(vm, &init_err), "plugins-e2e(off): engine.init");
            const auto run = engine.boot_and_run_scripts();
            CHECK(run.ok, "plugins-e2e(off): boot_and_run_scripts ok");
            CHECK(engine.loaded_plugins().empty(), "plugins-e2e(off): no plugins loaded");
            CHECK(engine.plugin_errors().empty(), "plugins-e2e(off): no plugin errors");
            const auto ev = engine.eval("$pxp_plug_log == [:classes, :main] || raise($pxp_plug_log.inspect)",
                                        "(check_off)", 1);
            CHECK(ev.ok, "plugins-e2e(off): only Scripts.rxdata ran");
            engine.shutdown();
        }

        // Case B: enable_plugins = true (using default <save_root>/../plugins resolution).
        {
            pocketxp::platform::host::GraphicsHeadlessBackend gfx;
            pocketxp::host::AudioHeadless audio;
            pocketxp::host::InputHeadless input;
            pocketxp::ruby::EngineOptions opts;
            opts.game_path = plug_game_dir.string();
            opts.save_dir = plug_save_dir.string();
            opts.enable_plugins = true;
            opts.max_frames = 10;
            pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
            std::string init_err;
            CHECK(engine.init(vm, &init_err), "plugins-e2e(on): engine.init");
            const auto run = engine.boot_and_run_scripts();
            if (!run.ok) {
                std::fprintf(stderr, "FAIL (plugins-e2e on): %s: %s\n",
                             run.error_class.c_str(), run.error_message.c_str());
            }
            CHECK(run.ok, "plugins-e2e(on): game booted cleanly despite bad plugins");
            CHECK(engine.loaded_plugins().size() == 2, "plugins-e2e(on): 2 valid plugins loaded");
            CHECK(engine.plugin_errors().size() == 2, "plugins-e2e(on): 2 bad plugins rescued");
            const auto ev = engine.eval(R"RUBY(
              expected = [:classes, [:global, :ready], :per_game, :main]
              raise "order mismatch: #{$pxp_plug_log.inspect}" unless $pxp_plug_log == expected
              raise 'Ruby loaded_plugins mismatch' unless PocketXP.loaded_plugins.size == 2
              raise 'Ruby plugin_errors mismatch' unless PocketXP.plugin_errors.size == 2
              true
            )RUBY", "(check_on)", 1);
            if (!ev.ok) {
                std::fprintf(stderr, "FAIL (plugins-e2e check): %s: %s\n",
                             ev.error_class.c_str(), ev.error_message.c_str());
            }
            CHECK(ev.ok, "plugins-e2e(on): plugins ran in order before Main & errors exposed to Ruby");
            engine.shutdown();
        }
    }

    // 2m. Verify PocketXP::BottomScreen dual-screen API (single-screen no-op, 320x240 RGBA upload,
    //     revision dirty skip, raw touch edges, SELECT system-HUD override isolation, Watch pulse,
    //     and disposed bitmap safety).
    {
        const fs::path bs_save_dir = temp_root / "bottom_screen_e2e";
        fs::remove_all(bs_save_dir, ec);
        fs::create_directories(bs_save_dir, ec);

        // Part A: Single-screen default platform is a safe no-op.
        {
            pocketxp::platform::host::GraphicsHeadlessBackend gfx;
            pocketxp::host::AudioHeadless audio;
            pocketxp::host::InputHeadless input;
            pocketxp::ruby::EngineOptions opts;
            opts.game_path = pxp_path.string();
            opts.save_dir = bs_save_dir.string();
            opts.max_frames = 10;
            pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
            std::string init_err;
            CHECK(engine.init(vm, &init_err), "bottom-screen(single): engine.init");
            const auto ev = engine.eval(R"RUBY(
              raise 'single screen should not be available' if PocketXP::BottomScreen.available?
              raise 'width != 320' unless PocketXP::BottomScreen.width == 320
              raise 'height != 240' unless PocketXP::BottomScreen.height == 240
              raise 'active should be false' if PocketXP::BottomScreen.active?
              raise 'system_hud_active should be true' unless PocketXP::BottomScreen.system_hud_active?
              bmp = PocketXP::BottomScreen.create_bitmap
              raise 'create_bitmap size mismatch' unless bmp.width == 320 && bmp.height == 240
              raise 'single screen should remain inactive' if PocketXP::BottomScreen.active?
              Graphics.update
              raise 'touch should be false' if PocketXP::BottomScreen.touch_pressed?
              PocketXP::BottomScreen.bitmap = nil
              bmp.dispose
              true
            )RUBY", "(bottom_screen_single)", 1);
            CHECK(ev.ok, "bottom-screen(single): safe no-op on single-screen platforms");
            CHECK(gfx.bottom_screen_upload_count() == 0, "bottom-screen(single): zero uploads");
            engine.shutdown();
        }

        // Part B: Simulated 3DS dual-screen mode with pixel upload, touch routing, SELECT override.
        {
            pocketxp::platform::host::GraphicsHeadlessBackend gfx;
            gfx.set_bottom_screen_available(true);
            pocketxp::host::AudioHeadless audio;
            pocketxp::host::InputHeadless input;
            pocketxp::ruby::EngineOptions opts;
            opts.game_path = pxp_path.string();
            opts.save_dir = bs_save_dir.string();
            opts.max_frames = 30;
            pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
            std::string init_err;
            CHECK(engine.init(vm, &init_err), "bottom-screen(dual): engine.init");

            // Frame 1: create 320x240 bitmap, paint emerald color, upload on Graphics.update.
            auto ev = engine.eval(R"RUBY(
              raise 'dual screen should be available' unless PocketXP::BottomScreen.available?
              raise 'inactive before bitmap' if PocketXP::BottomScreen.active?
              $pxp_bs_bmp = PocketXP::BottomScreen.create_bitmap
              raise 'active after create_bitmap' unless PocketXP::BottomScreen.active?
              raise 'system_hud should be inactive' if PocketXP::BottomScreen.system_hud_active?
              $pxp_bs_bmp.fill_rect(0, 0, 320, 240, Color.new(34, 204, 136, 255))
              Graphics.update
              true
            )RUBY", "(bs_draw1)", 1);
            CHECK(ev.ok, "bottom-screen(dual): initial draw & upload");
            CHECK(gfx.bottom_screen_upload_count() == 1, "bottom-screen(dual): uploaded once");
            CHECK(gfx.bottom_screen_width() == 320 && gfx.bottom_screen_height() == 240,
                  "bottom-screen(dual): uploaded dimensions 320x240");
            const std::size_t px_off = (10U * 320U + 10U) * 4U;
            CHECK(gfx.bottom_screen_rgba().size() == 320U * 240U * 4U &&
                      gfx.bottom_screen_rgba()[px_off + 0] == 34 &&
                      gfx.bottom_screen_rgba()[px_off + 1] == 204 &&
                      gfx.bottom_screen_rgba()[px_off + 2] == 136 &&
                      gfx.bottom_screen_rgba()[px_off + 3] == 255,
                  "bottom-screen(dual): pixel (10,10) matches drawn RGBA");

            // Frame 2: static bitmap skips redundant upload; touch press delivers triggered + coords.
            input.set_touch(true, 123, 77);
            ev = engine.eval(R"RUBY(
              Graphics.update
              raise 'touch_pressed false' unless PocketXP::BottomScreen.touch_pressed?
              raise 'touch_triggered false' unless PocketXP::BottomScreen.touch_triggered?
              raise 'touch_released true' if PocketXP::BottomScreen.touch_released?
              raise 'touch_x mismatch' unless PocketXP::BottomScreen.touch_x == 123
              raise 'touch_y mismatch' unless PocketXP::BottomScreen.touch_y == 77
              true
            )RUBY", "(bs_touch1)", 1);
            CHECK(ev.ok, "bottom-screen(dual): raw touch press/trigger/coords delivered");
            CHECK(gfx.bottom_screen_upload_count() == 1, "bottom-screen(dual): static frame skipped re-upload");

            // Frame 3: mutate bitmap + keep holding touch -> upload_count==2, triggered==false.
            ev = engine.eval(R"RUBY(
              $pxp_bs_bmp.fill_rect(0, 0, 320, 240, Color.new(250, 40, 60, 255))
              Graphics.update
              raise 'touch_pressed should remain true' unless PocketXP::BottomScreen.touch_pressed?
              raise 'touch_triggered should clear on hold' if PocketXP::BottomScreen.touch_triggered?
              true
            )RUBY", "(bs_touch2)", 1);
            CHECK(ev.ok, "bottom-screen(dual): mutated bitmap uploaded & touch hold verified");
            CHECK(gfx.bottom_screen_upload_count() == 2, "bottom-screen(dual): mutated frame re-uploaded");
            CHECK(gfx.bottom_screen_rgba()[px_off + 0] == 250 &&
                      gfx.bottom_screen_rgba()[px_off + 1] == 40 &&
                      gfx.bottom_screen_rgba()[px_off + 2] == 60,
                  "bottom-screen(dual): updated pixel matches new color");

            // Frame 4: release touch -> touch_released? == true.
            input.set_touch(false, 123, 77);
            ev = engine.eval(R"RUBY(
              Graphics.update
              raise 'touch_pressed should be false' if PocketXP::BottomScreen.touch_pressed?
              raise 'touch_released should be true' unless PocketXP::BottomScreen.touch_released?
              true
            )RUBY", "(bs_touch3)", 1);
            CHECK(ev.ok, "bottom-screen(dual): touch release edge delivered");

            // Frame 5: SELECT system-HUD override suppresses BottomScreen touches and uploads.
            engine.set_bottom_screen_system_hud_override(true);
            input.set_touch(true, 50, 200);
            ev = engine.eval(R"RUBY(
              Graphics.update
              raise 'active should be false under system HUD override' if PocketXP::BottomScreen.active?
              raise 'system_hud_active should be true' unless PocketXP::BottomScreen.system_hud_active?
              raise 'touch leaked during override' if PocketXP::BottomScreen.touch_pressed? || PocketXP::BottomScreen.touch_triggered?
              raise 'touch_x leaked' unless PocketXP::BottomScreen.touch_x == 0 && PocketXP::BottomScreen.touch_y == 0
              true
            )RUBY", "(bs_override_on)", 1);
            CHECK(ev.ok, "bottom-screen(dual): SELECT override suppresses BottomScreen touch & upload");
            CHECK(gfx.bottom_screen_upload_count() == 2, "bottom-screen(dual): no upload during system HUD override");

            // Frame 6: clearing SELECT override restores active? and triggers clean re-upload.
            engine.set_bottom_screen_system_hud_override(false);
            input.set_touch(false, 0, 0);
            input.inject_button_pulse(pocketxp::pal::Button::X);
            ev = engine.eval(R"RUBY(
              Graphics.update
              raise 'active should restore after override cleared' unless PocketXP::BottomScreen.active?
              raise 'Watch MENU(X) pulse missed' unless Input.trigger?(Input::X)
              Graphics.update
              raise 'Watch MENU(X) pulse stuck' if Input.press?(Input::X)
              true
            )RUBY", "(bs_override_off)", 1);
            CHECK(ev.ok, "bottom-screen(dual): clearing override restores canvas + 1-frame button pulse works");
            CHECK(gfx.bottom_screen_upload_count() == 3, "bottom-screen(dual): re-uploaded after override cleared");

            // C++ trigger_autosave_now + disposed bitmap auto-deactivation.
            ev = engine.eval(R"RUBY(
              $pxp_bs_auto_fired = 0
              PocketXP::Autosave.register { $pxp_bs_auto_fired += 1; true }
              true
            )RUBY", "(bs_auto_setup)", 1);
            CHECK(ev.ok && engine.trigger_autosave_now(true), "bottom-screen(dual): C++ trigger_autosave_now succeeded");
            ev = engine.eval(R"RUBY(
              raise 'autosave callback not called' unless $pxp_bs_auto_fired == 1
              PocketXP::Autosave.clear_callback
              $pxp_bs_bmp.dispose
              Graphics.update
              raise 'disposed bitmap must deactivate BottomScreen' if PocketXP::BottomScreen.active?
              PocketXP::BottomScreen.bitmap = nil
              true
            )RUBY", "(bs_dispose)", 1);
            if (!ev.ok) {
                std::fprintf(stderr, "FAIL (bs_dispose): %s: %s\n",
                             ev.error_class.c_str(), ev.error_message.c_str());
            }
            CHECK(ev.ok, "bottom-screen(dual): disposed bitmap safely deactivates BottomScreen");
            engine.shutdown();
        }
    }

    // 2n. Verify Fast Boot Acceleration: on_boot_progress stages, GC-paused large load_data
    //     (>= 512 KiB / >= 1 MiB) restoring GC cleanly even on error, and YARV bytecode cache
    //     (cold miss -> atomic write -> warm hit -> corrupt fallback -> script-change invalidation).
    {
        const fs::path boot_root = temp_root / "boot_accel_e2e";
        const fs::path boot_game_dir = boot_root / "game";
        const fs::path boot_save_dir = boot_root / "saves" / "fast_slug";
        fs::remove_all(boot_root, ec);
        fs::create_directories(boot_game_dir / "Data", ec);
        fs::create_directories(boot_save_dir, ec);

        {
            std::ofstream ini(boot_game_dir / "Game.ini", std::ios::binary);
            ini << "[Game]\nTitle=BootAccelTest\nScripts=Data\\Scripts.rxdata\n";
        }

        // Write a >1 MiB synthetic Marshal blob to verify large load_data progress + GC pause restore.
        const std::string big_data_path = (boot_game_dir / "Data" / "BigTable.rxdata").string();
        const std::string bad_data_path = (boot_game_dir / "Data" / "CorruptBig.rxdata").string();
        {
            const std::string prep_rb =
                "blob = Marshal.dump('X' * (1100 * 1024))\n"
                "corrupt = 'BAD_MARSHAL' + ('Z' * (1100 * 1024))\n"
                "write_raw = lambda do |p, b|\n"
                "  if File.respond_to?(:__pxp_orig_open)\n"
                "    File.__pxp_orig_open(p, 'wb') { |f| f.write(b) }\n"
                "  else\n"
                "    File.binwrite(p, b)\n"
                "  end\n"
                "end\n"
                "write_raw.call('" + big_data_path + "', blob)\n"
                "write_raw.call('" + bad_data_path + "', corrupt)\n";
            const auto bres = vm.eval(prep_rb, "(prep_big_data)", 1);
            CHECK(bres.ok, "boot-accel: generated >1 MiB synthetic Marshal fixtures");
        }

        auto write_scripts_version = [&](const std::string& version_tag) -> bool {
            const std::string scripts_out = (boot_game_dir / "Data" / "Scripts.rxdata").string();
            const std::string rb =
                "require 'zlib'\n"
                "s1 = \"module BootAccelMod; VERSION = '" + version_tag + "'; def self.val; 40 + 2; end; end\\n\"\n"
                "s2 = \"$pxp_boot_ver = BootAccelMod::VERSION\\n$pxp_boot_val = BootAccelMod.val\\n\"\n"
                "s3 = \"big = load_data('Data/BigTable.rxdata')\\n"
                "raise 'big size mismatch' unless big.bytesize == 1100 * 1024\\n"
                "raise 'GC left disabled after big load_data' if GC.enable\\n"
                "begin; load_data('Data/CorruptBig.rxdata'); rescue TypeError, ArgumentError; end\\n"
                "raise 'GC left disabled after corrupt load_data' if GC.enable\\n"
                "Graphics.update\\n\"\n"
                "arr = [[1, 'CoreMod', Zlib::Deflate.deflate(s1)], "
                "[2, 'InitState', Zlib::Deflate.deflate(s2)], "
                "[3, 'Main', Zlib::Deflate.deflate(s3)]]\n"
                "blob = Marshal.dump(arr)\n"
                "out_path = '" + scripts_out + "'\n"
                "if File.respond_to?(:__pxp_orig_open)\n"
                "  File.__pxp_orig_open(out_path, 'wb') { |f| f.write(blob) }\n"
                "else\n"
                "  File.binwrite(out_path, blob)\n"
                "end\n";
            return vm.eval(rb, "(write_boot_scripts)", 1).ok;
        };

        CHECK(write_scripts_version("V1"), "boot-accel: wrote Scripts.rxdata V1");

        const fs::path expected_cache = boot_root / "saves" / "cache" / "fast_slug_iseq.bin";
        auto run_boot_once = [&](bool& out_hit, std::vector<std::string>& out_stages) -> bool {
            out_stages.clear();
            pocketxp::platform::host::GraphicsHeadlessBackend gfx;
            pocketxp::host::AudioHeadless audio;
            pocketxp::host::InputHeadless input;
            pocketxp::ruby::EngineOptions opts;
            opts.game_path = boot_game_dir.string();
            opts.save_dir = boot_save_dir.string();
            opts.game_slug = "fast_slug";
            opts.enable_iseq_cache = true;
            opts.max_frames = 10;
            opts.on_boot_progress = [&](std::string_view stage, std::size_t, std::size_t) {
                out_stages.emplace_back(stage);
            };
            pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
            std::string init_err;
            if (!engine.init(vm, &init_err)) {
                return false;
            }
            const auto run = engine.boot_and_run_scripts();
            out_hit = engine.iseq_cache_hit();
            if (!run.ok) {
                std::fprintf(stderr, "FAIL (boot-accel run): %s: %s\n",
                             run.error_class.c_str(), run.error_message.c_str());
            }
            engine.shutdown();
            return run.ok;
        };

        // 1. Cold boot: miss -> compiles & writes cache atomically, emits progress stages.
        bool hit1 = true;
        std::vector<std::string> stages1;
        CHECK(run_boot_once(hit1, stages1), "boot-accel(cold): boot succeeded");
        CHECK(!hit1, "boot-accel(cold): initial boot is cache miss");
        CHECK(fs::is_regular_file(expected_cache), "boot-accel(cold): cache written to <save_root>/cache/<slug>_iseq.bin");
        CHECK(!fs::exists(expected_cache.string() + ".tmp"), "boot-accel(cold): no leftover .tmp file");
        const bool saw_mount = std::find(stages1.begin(), stages1.end(), "Mounting archive") != stages1.end();
        const bool saw_compile = std::find(stages1.begin(), stages1.end(), "Compiling scripts") != stages1.end();
        const bool saw_big_data = std::find(stages1.begin(), stages1.end(), "Loading data") != stages1.end();
        CHECK(saw_mount && saw_compile && saw_big_data,
              "boot-accel(cold): emitted Mounting archive, Compiling scripts, and Loading data progress stages");

        // 2. Warm boot: cache HIT with identical Scripts.rxdata.
        bool hit2 = false;
        std::vector<std::string> stages2;
        CHECK(run_boot_once(hit2, stages2), "boot-accel(warm): boot succeeded");
        CHECK(hit2, "boot-accel(warm): second boot hit YARV bytecode cache");
        CHECK(std::find(stages2.begin(), stages2.end(), "Loading script cache") != stages2.end(),
              "boot-accel(warm): emitted Loading script cache progress stage");

        // 3. Corrupt cache fallback: flip bytes in cache file -> graceful fallback & clean rebuild.
        {
            std::fstream cf(expected_cache, std::ios::binary | std::ios::in | std::ios::out);
            cf.seekp(16, std::ios::beg);
            const char junk[8] = {'B', 'A', 'D', 'C', 'A', 'C', 'H', 'E'};
            cf.write(junk, sizeof(junk));
        }
        bool hit3 = true;
        std::vector<std::string> stages3;
        CHECK(run_boot_once(hit3, stages3), "boot-accel(corrupt): recovered cleanly via source fallback");
        CHECK(!hit3, "boot-accel(corrupt): corrupt cache rejected cleanly");

        // 3b. Truncated header & oversized entry-count YARV cache files -> graceful fallback.
        {
            std::ofstream tf(expected_cache, std::ios::binary | std::ios::trunc);
            const char tiny[5] = {'P', 'X', 'I', 'S', 1};
            tf.write(tiny, sizeof(tiny));
        }
        bool hit3b = true;
        std::vector<std::string> stages3b;
        CHECK(run_boot_once(hit3b, stages3b), "boot-accel(truncated): recovered cleanly via source fallback");
        CHECK(!hit3b, "boot-accel(truncated): truncated cache rejected cleanly");

        {
            // Keep valid header bytes up to script_count, then overwrite tail with huge lengths.
            std::ifstream in(expected_cache, std::ios::binary);
            std::string blob((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            in.close();
            if (blob.size() > 40) {
                blob.resize(blob.size() - 12);
                for (std::size_t k = blob.size() > 20 ? blob.size() - 20 : 0; k < blob.size(); ++k) {
                    blob[k] = static_cast<char>(0xFF);
                }
            }
            std::ofstream out(expected_cache, std::ios::binary | std::ios::trunc);
            out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
        }
        bool hit3c = true;
        std::vector<std::string> stages3c;
        CHECK(run_boot_once(hit3c, stages3c), "boot-accel(corrupt-payload): recovered cleanly via source fallback");
        CHECK(!hit3c, "boot-accel(corrupt-payload): corrupt payload cache rejected cleanly");

        // 4. Script-change invalidation: update Scripts.rxdata V1 -> V2 -> miss, runs V2, updates cache.
        CHECK(write_scripts_version("V2"), "boot-accel: wrote Scripts.rxdata V2");
        bool hit4 = true;
        std::vector<std::string> stages4;
        CHECK(run_boot_once(hit4, stages4), "boot-accel(v2-miss): boot succeeded with V2");
        CHECK(!hit4, "boot-accel(v2-miss): hash mismatch invalidated stale V1 cache");
        {
            const auto check_v2 = vm.eval("$pxp_boot_ver == 'V2' && $pxp_boot_val == 42 || raise($pxp_boot_ver.inspect)",
                                          "(check_v2)", 1);
            CHECK(check_v2.ok, "boot-accel(v2-miss): executed updated V2 scripts");
        }

        // 5. Subsequent V2 boot hits the refreshed V2 cache!
        bool hit5 = false;
        std::vector<std::string> stages5;
        CHECK(run_boot_once(hit5, stages5), "boot-accel(v2-hit): boot succeeded");
        CHECK(hit5, "boot-accel(v2-hit): refreshed V2 cache hit");
    }

    // 2o. Visual fidelity Ruby E2E: Bitmap#blur/radial_blur/gradient_fill_rect,
    // Font#outline/out_color/shadow, Sprite#wave_*, and Graphics.transition edge cases.
    {
        const fs::path fx_dir = temp_root / "fx_e2e_proj";
        fs::create_directories(fx_dir / "Data", ec);
        write_text_file(fx_dir / "Game.ini", "[Game]\nTitle=EffectsE2E\nScripts=Data/Scripts.rxdata\n");

        const std::string fx_script = R"RUBY(
# 1. Bitmap#gradient_fill_rect + blur + radial_blur
b = Bitmap.new(16, 16)
b.gradient_fill_rect(0, 0, 16, 16, Color.new(255, 0, 0, 255), Color.new(0, 0, 255, 255), false)
p0 = b.get_pixel(0, 8)
p1 = b.get_pixel(15, 8)
raise "gradient start mismatch" unless p0.red > 240 && p0.blue < 10
raise "gradient end mismatch" unless p1.blue > 240 && p1.red < 10
b.blur
b.radial_blur(45.0, 8)

# 2. Font#outline / out_color / shadow crisp single-pass render
tb = Bitmap.new(64, 32)
tb.font.size = 16
tb.font.color = Color.new(255, 255, 255, 255)
tb.font.outline = true
tb.font.out_color = Color.new(0, 0, 220, 128)
tb.font.shadow = true
tb.draw_text(4, 4, 56, 24, "OK", 0)
found_outline = false
64.times do |x|
  32.times do |y|
    px = tb.get_pixel(x, y)
    if px.blue > 180 && px.red < 20 && px.alpha > 10
      raise "outline alpha compounded: #{px.alpha}" if px.alpha > 145
      found_outline = true
    end
  end
end
raise "outline pixel not found" unless found_outline

# 3. Sprite#wave_* + Graphics.transition (vague=0, vague=255, missing mask, Bitmap mask)
Graphics.resize_screen(64, 64)
bg1 = Bitmap.new(64, 64)
bg1.fill_rect(0, 0, 64, 64, Color.new(200, 30, 30, 255))
bg2 = Bitmap.new(64, 64)
bg2.fill_rect(0, 0, 64, 64, Color.new(30, 200, 60, 255))
mask = Bitmap.new(64, 64)
mask.gradient_fill_rect(0, 0, 64, 64, Color.new(0, 0, 0, 255), Color.new(255, 255, 255, 255), false)

sp = Sprite.new
sp.bitmap = bg1
sp.wave_amp = 6.0
sp.wave_length = 32.0
sp.wave_speed = 120.0
sp.update
raise "wave_phase did not advance" unless sp.wave_phase > 0.0
Graphics.freeze
sp.wave_amp = 0.0
sp.bitmap = bg2
Graphics.transition(2, mask, 0)
Graphics.freeze
sp.bitmap = bg1
Graphics.transition(2, "Graphics/Transitions/DoesNotExist", 255)
snap = Graphics.snap_to_bitmap
c = snap.get_pixel(16, 16)
raise "transition end pixel mismatch: #{c.red},#{c.green}" unless c.red > 180 && c.green < 60
snap.dispose
sp.dispose
bg1.dispose
bg2.dispose
mask.dispose
tb.dispose
b.dispose
$pxp_fx_e2e_ok = true
)RUBY";

        write_text_file(fx_dir / "Data" / "fx_main.rb", fx_script);
        const auto enc = vm.eval(
            "require 'zlib'\n"
            "src = File.__pxp_orig_open('" + (fx_dir / "Data" / "fx_main.rb").string() + "', 'rb') { |f| f.read }\n"
            "data = [[1, 'Main', Zlib::Deflate.deflate(src)]]\n"
            "File.__pxp_orig_open('" + (fx_dir / "Data" / "Scripts.rxdata").string() + "', 'wb') { |f| f.write(Marshal.dump(data)) }\n",
            "(pack_fx_scripts)", 1);
        CHECK(enc.ok, "fx-e2e: created synthetic Scripts.rxdata");

        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.game_path = fx_dir.string();
        opts.save_dir = (fx_dir / "saves").string();
        opts.max_frames = 30;
        pocketxp::ruby::EngineRuntime eng(gfx, audio, input, std::move(opts));
        std::string err;
        CHECK(eng.init(vm, &err), "fx-e2e: engine init succeeded");
        const auto res = eng.boot_and_run_scripts();
        if (!res.ok) {
            std::fprintf(stderr, "fx-e2e error: %s: %s\n", res.error_class.c_str(), res.error_message.c_str());
        }
        CHECK(res.ok, "fx-e2e: visual effects E2E script succeeded");
        const auto chk = vm.eval("$pxp_fx_e2e_ok == true || raise('flag missing')", "(chk_fx)", 1);
        CHECK(chk.ok, "fx-e2e: verified all pixel and transition assertions in Ruby");
        eng.shutdown();
    }

    // 2p. Official Dual-Screen Plugin SDK Example Plugins E2E:
    // Loads the real MIT example plugins from examples/plugins/ plus a broken plugin to verify
    // BottomScreen rendering, dirty-signature caching, touch shortcuts, custom autosave guard,
    // and error isolation.
#ifdef POCKETXP_SOURCE_DIR
    {
        const fs::path ex_src_dir = fs::path(POCKETXP_SOURCE_DIR) / "examples" / "plugins";
        const fs::path ex_proj = temp_root / "example_plugins_e2e";
        const fs::path ex_plugins_dir = ex_proj / "sd_plugins";
        const fs::path ex_save_dir = ex_proj / "saves";
        fs::create_directories(ex_proj / "Data", ec);
        fs::create_directories(ex_plugins_dir, ec);
        fs::create_directories(ex_save_dir, ec);

        // Copy all 3 official example plugins + 1 deliberately broken plugin to test isolation.
        const std::vector<std::string> ex_files = {
            "01_rpg_party_hud_template.rb",
            "02_touch_shortcuts_pad.rb",
            "03_autosave_custom_guard.rb",
        };
        for (const auto& name : ex_files) {
            const fs::path src = ex_src_dir / name;
            CHECK(fs::exists(src), "example-plugins: source file exists");
            fs::copy_file(src, ex_plugins_dir / name, fs::copy_options::overwrite_existing, ec);
        }
        write_text_file(ex_plugins_dir / "99_broken_isolation_check.rb",
                        "raise 'intentional plugin crash for isolation test'\n");

        write_text_file(ex_proj / "Game.ini", "[Game]\nTitle=PluginSdkE2E\nScripts=Data/Scripts.rxdata\n");
        const std::string boot_rb = R"RUBY(
class Scene_Map; end
ActorStub = Struct.new(:name, :level, :hp, :maxhp, :sp, :maxsp)
PartyStub = Struct.new(:actors, :gold)
MapStub   = Struct.new(:map_id, :display_name)
$scene = Scene_Map.new
$game_party = PartyStub.new([ActorStub.new('Aria', 12, 85, 100, 30, 50)], 450)
$game_map   = MapStub.new(7, 'Harbor Town')
$game_switches = { 99 => false }
)RUBY";
        write_text_file(ex_proj / "Data" / "boot_stub.rb", boot_rb);
        const auto enc = vm.eval(
            "require 'zlib'\n"
            "src = File.__pxp_orig_open('" + (ex_proj / "Data" / "boot_stub.rb").string() + "', 'rb') { |f| f.read }\n"
            "data = [[1, 'Setup', Zlib::Deflate.deflate(src)], [2, 'Main', Zlib::Deflate.deflate('true')]]\n"
            "File.__pxp_orig_open('" + (ex_proj / "Data" / "Scripts.rxdata").string() + "', 'wb') { |f| f.write(Marshal.dump(data)) }\n",
            "(pack_ex_plugin_scripts)", 1);
        CHECK(enc.ok, "example-plugins: packed Scripts.rxdata");

        pocketxp::platform::host::GraphicsHeadlessBackend gfx;
        gfx.set_bottom_screen_available(true);
        pocketxp::host::AudioHeadless audio;
        pocketxp::host::InputHeadless input;
        pocketxp::ruby::EngineOptions opts;
        opts.game_path = ex_proj.string();
        opts.save_dir = ex_save_dir.string();
        opts.plugins_dir = ex_plugins_dir.string();
        opts.game_slug = "plugin_sdk_demo";
        opts.enable_plugins = true;
        opts.max_frames = 40;

        pocketxp::ruby::EngineRuntime eng(gfx, audio, input, std::move(opts));
        std::string err;
        CHECK(eng.init(vm, &err), "example-plugins: engine init succeeded");
        const auto res = eng.boot_and_run_scripts();
        CHECK(res.ok, "example-plugins: boot succeeded despite broken 4th plugin");
        CHECK(eng.loaded_plugins().size() == 3, "example-plugins: all 3 valid example plugins loaded");
        CHECK(eng.plugin_errors().size() == 1, "example-plugins: broken 4th plugin isolated cleanly");

        // 1. Verify Plugin 02 (TouchShortcutsPad) owns BottomScreen, renders, and pulses Input::X + SAVE!
        auto ev = eng.eval(R"RUBY(
          raise 'TouchShortcutsPad missing' unless defined?(PocketXPExamples::TouchShortcutsPad)
          raise 'BottomScreen not active' unless PocketXP::BottomScreen.active?
          Graphics.update
          true
        )RUBY", "(ex_plug_02_draw)", 1);
        CHECK(ev.ok, "example-plugins: Plugin 02 active and drew to BottomScreen");
        CHECK(gfx.bottom_screen_upload_count() >= 1, "example-plugins: BottomScreen uploaded RGBA frame");

        // Tap MENU tile (x=50, y=80) -> triggers tap_count==1 & pulses Input::X on next frame!
        input.set_touch(true, 50, 80);
        ev = eng.eval(R"RUBY(
          Graphics.update
          raise 'MENU tile not triggered' unless PocketXPExamples::TouchShortcutsPad.last_triggered == :menu
          raise 'tap_count mismatch' unless PocketXPExamples::TouchShortcutsPad.tap_count == 1
          true
        )RUBY", "(ex_plug_02_tap_menu)", 1);
        CHECK(ev.ok, "example-plugins: Plugin 02 MENU tile handled touch");

        // Release touch -> verify pulsed Input::X is visible on the next frame!
        input.set_touch(false, 50, 80);
        ev = eng.eval(R"RUBY(
          Graphics.update
          raise 'pulsed Input::X not delivered' unless Input.trigger?(Input::X)
          true
        )RUBY", "(ex_plug_02_pulse_x)", 1);
        CHECK(ev.ok, "example-plugins: Plugin 02 pulsed Input::X cleanly");

        // 2. Verify Plugin 03 (AutosaveCustomGuard) blocks when party KO'd or cutscene switch on,
        //    and writes CustomAutosave.rxdata cleanly when safe!
        ev = eng.eval(R"RUBY(
          $game_party.actors[0].hp = 0
          ok_ko = PocketXP::Autosave.trigger_now(true)
          raise 'should block when KO' if ok_ko
          raise 'wrong block reason' unless PocketXPExamples::AutosaveCustomGuard.last_blocked_reason == :party_ko

          $game_party.actors[0].hp = 85
          $game_switches[99] = true
          ok_cs = PocketXP::Autosave.trigger_now(true)
          raise 'should block during cutscene' if ok_cs
          raise 'wrong cutscene reason' unless PocketXPExamples::AutosaveCustomGuard.last_blocked_reason == :cutscene_switch

          $game_switches[99] = false
          ok_safe = PocketXP::Autosave.trigger_now(true)
          raise 'safe autosave failed' unless ok_safe
          raise 'saves_completed mismatch' unless PocketXPExamples::AutosaveCustomGuard.saves_completed == 1
          true
        )RUBY", "(ex_plug_03_guard)", 1);
        CHECK(ev.ok, "example-plugins: Plugin 03 custom autosave guard verified");
        CHECK(fs::exists(ex_save_dir / "CustomAutosave.rxdata"),
              "example-plugins: Plugin 03 wrote CustomAutosave.rxdata");

        // 3. Switch BottomScreen back to Plugin 01 (RpgPartyHud) and verify dirty-signature caching & touch!
        ev = eng.eval(R"RUBY(
          PocketXP::BottomScreen.bitmap = PocketXPExamples::RpgPartyHud.canvas
          PocketXPExamples::RpgPartyHud.refresh!
          Graphics.update
          true
        )RUBY", "(ex_plug_01_attach)", 1);
        CHECK(ev.ok, "example-plugins: Plugin 01 attached and rendered RPG party HUD");
        const std::uint64_t uploads_after_first = gfx.bottom_screen_upload_count();
        ev = eng.eval("Graphics.update; true", "(ex_plug_01_idle)", 1);
        CHECK(ev.ok && gfx.bottom_screen_upload_count() == uploads_after_first,
              "example-plugins: Plugin 01 skipped GPU re-upload on unchanged idle frame");

        // Mutate party gold -> Plugin 01 detects signature change and redraws!
        ev = eng.eval("$game_party.gold = 999; Graphics.update; true", "(ex_plug_01_dirty)", 1);
        CHECK(ev.ok && gfx.bottom_screen_upload_count() > uploads_after_first,
              "example-plugins: Plugin 01 redrew & re-uploaded when party gold changed");

        // Cleanup bitmaps & shut down cleanly.
        ev = eng.eval(R"RUBY(
          PocketXP::Autosave.clear_callback
          PocketXP::BottomScreen.bitmap = nil
          PocketXPExamples::RpgPartyHud.canvas.dispose if PocketXPExamples::RpgPartyHud.canvas
          PocketXPExamples::TouchShortcutsPad.canvas.dispose if PocketXPExamples::TouchShortcutsPad.canvas
          true
        )RUBY", "(ex_plug_cleanup)", 1);
        CHECK(ev.ok, "example-plugins: cleanup succeeded");
        eng.shutdown();
    }
#endif

    vm.shutdown();
    fs::remove_all(temp_root, ec);

    if (g_failures > 0) {
        std::fprintf(stderr, "E2E test FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::puts("E2E test PASSED (loose + .pxp TEX_PICA/AUD_ADPCM)");
    return 0;
}
