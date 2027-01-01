load "/work/runtime/scripts/rgss1_preload.rb"
lb = "\x80".b[0]
p [:lb_class, lb.class]
p [:int_lt, String.instance_method(:<).owner, Integer.instance_method(:<).owner, Integer.instance_method(:<=>).owner]
p [:int_lt_lb, (0 < lb)]
p [:int_gt_lb, (0 > lb)]
p [:int_le_lb, (0 <= lb)]
p [:int_ge_lb, (0 >= lb)]
p [:lb_lt_int, (lb < 5)]
p [:lb_lt_lb, (lb < "\x90".b[0])]
p [:lb_lt_str, (lb < "\x90")]
p [:str_lt_lb, ("\x01" < lb)]
p [:cmp, (lb <=> 5), (lb <=> "\x90".b[0]), (5 <=> lb)]
p [:between, lb.between?(1, 200)]
p [:clamp, lb.clamp(1, 200)]
p [:sort, [lb, 5].sort]
begin
  puts "int<legacy lb in times-loop style"
  count = lb
  index = 0
  while index < count
    index += 1
  end
  p index
rescue Exception => e
  p [e.class, e.message]
  puts e.backtrace.first(8)
end
