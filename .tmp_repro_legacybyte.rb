# Temporary repro (deleted after diagnosis; never committed).
# Emulates the LegacyByte comparison surface against CRuby 3.1 Integer#<.
class LB < String
  def __pxp_byte; getbyte(0) || 0; end
  def coerce(other); [other, __pxp_byte]; end
  def ==(other)
    return __pxp_byte == other if other.is_a?(Numeric)
    super
  end
  def <=>(other)
    return __pxp_byte <=> other if other.is_a?(Numeric)
    super
  end
  def <(other)
    return __pxp_byte < other if other.is_a?(Numeric)
    super
  end
end

a = LB.new("\x05")
puts 'int < lb:'
begin
  p(1 < a)
rescue StandardError => e
  puts "RAISED #{e.class}: #{e.message}"
  p e.backtrace[0, 4]
end
puts 'lb < lb:'
begin
  p(LB.new("\x03") < LB.new("\x05"))
rescue StandardError => e
  puts "RAISED #{e.class}: #{e.message}"
  p e.backtrace[0, 4]
end
puts 'lb < int:'
begin
  p(LB.new("\x03") < 5)
rescue StandardError => e
  puts "RAISED #{e.class}: #{e.message}"
end
