# Temporary reproduction probe (not committed).
load '/work/runtime/scripts/rgss1_preload.rb'
require 'stringio'

def try(label)
  result = yield
  puts "OK   #{label} => #{result.inspect}"
rescue Exception => e
  puts "FAIL #{label}: #{e.class}: #{e.message.to_s.lines.first}"
  e.backtrace.first(4).each do |l|
    puts "      #{l}"
  end
end

try('byte times')   { n = 0; "5"[0].times { n += 1 }; n }
try('int < byte')   { 0 < "5"[0] }
try('byte < int')   { "5"[0] < 10 }
try('byte < byte')  { "5"[0] < "6"[0] }
try('byte == int')  { "5"[0] == 53 }
try('int == byte')  { 53 == "5"[0] }
try('byte case')    { case "5"[0]; when 53 then true; else false; end }
try('byte upto')    { a = []; "3"[0].upto(5) { |i| a << i }; a }
try('byte + int')   { "5"[0] + 1 }
try('int + byte')   { 1 + "5"[0] }
try('byte to_int')  { "5"[0].to_int }
try('float < byte') { 0.5 < "5"[0] }

# OGG-page-like flow via StringIO (as the VFS shim returns)
try('ogg page parse') do
  io = StringIO.new("OggS" + "\x00" * 22 + "\x02" + "\xff\x00")
  header = io.read(27)
  seg = header[26]
  total = 0
  seg.times { total += io.getc }
  total
end
