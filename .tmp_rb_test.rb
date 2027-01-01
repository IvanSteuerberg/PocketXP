def outer
  x = 1
  y = "z"
  i = 0
  while i < y
    i += 1
  end
end
begin
  outer
rescue => e
  puts e.class
  puts e.message
  puts e.backtrace.first(10)
end
begin
  1 < "z"
rescue => e
  puts e.class
  puts e.message
  puts e.backtrace.first(10)
end
