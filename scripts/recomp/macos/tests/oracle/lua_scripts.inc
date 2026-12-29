{"arith", "local r={} for _,p in ipairs{{7,3},{-7,3},{7,-3},{-7,-3},{math.mininteger,-1},{2^53,3},{-7.5,2},{1e308,10}} do local a,b=p[1],p[2] "
 "r[#r+1]=string.format('%s %s %s %s %s',a+b,a*b,a//b,a%b,a/b) end return table.concat(r,'|')",
 "10 21 2 1 2.3333333333333|-4 -21 -3 2 -2.3333333333333|4 -21 -3 -2 -2.3333333333333|-10 21 2 -1 2.3333333333333|"
 "9223372036854775807 -9223372036854775808 -9223372036854775808 0 9.2233720368548e+18|9.007199254741e+15 2.7021597764223e+16 3.0023997515803e+15 2.0 3.0023997515803e+15|"
 "-5.5 -15.0 -4.0 0.5 -3.75|1e+308 inf 1e+307 6.0 1e+307"},
{"bits", "local r={} for _,n in ipairs{0,1,31,32,63,64,65,-1,-63,-64} do r[#r+1]=string.format('%x/%x',0x123456789abcdef0<<n,0x923456789abcdef0>>n) end "
 "r[#r+1]=~5 & 0xff r[#r+1]=5~3 r[#r+1]=(-1>>1)==math.maxinteger and 'max' or 'no' return table.concat(r,' ')",
 "123456789abcdef0/923456789abcdef0 2468acf13579bde0/491a2b3c4d5e6f78 4d5e6f7800000000/12468acf1 9abcdef000000000/92345678 0/1 0/0 0/0 "
 "91a2b3c4d5e6f78/2468acf13579bde0 0/0 0/0 250 6 max"},
{"sieve", "local n,c,s=20000,0,{} for i=2,n do s[i]=true end for i=2,n do if s[i] then c=c+1 for j=i*i,n,i do s[j]=nil end end end return tostring(c)", "2262"},
{"fib", "local function f(n) if n<2 then return n end return f(n-1)+f(n-2) end return tostring(f(22))", "17711"},
{"strings", "local s=string.rep('The quick brown fox ',20) local n=0 for w in s:gmatch('%a+') do n=n+#w end "
 "return n..s:sub(5,9)..s:upper():lower():reverse():sub(1,6)..s:gsub('quick','slow'):len()..('%5.2f|%-6d|%x|%q'):format(3.14159,42,255,'a\\nb')",
 "320quick xof n380 3.14|42    |ff|\"a\\\nb\""},
{"sort", "local x,t=12345,{} for i=1,2000 do x=(x*1103515245+12345)%2147483648 t[i]=x end table.sort(t) for i=2,#t do assert(t[i-1]<=t[i]) end "
 "table.sort(t,function(a,b) return a%1000<b%1000 end) for i=2,#t do assert(t[i-1]%1000<=t[i]%1000) end return tostring(#t)", "2000"},
{"errors", "local r={} for i=1,50 do local ok,e=pcall(function() if i%3==0 then error({i}) elseif i%3==1 then error('s'..i,0) else local x=nil; return x.y end end) "
 "r[#r+1]=type(e)=='table' and e[1] or #e end return table.concat(r,',')",
 "2,61,3,2,61,6,2,61,9,3,61,12,3,61,15,3,61,18,3,61,21,3,61,24,3,61,27,3,61,30,3,61,33,3,61,36,3,61,39,3,61,42,3,61,45,3,61,48,3,61"},
{"coroutines", "local function gen(n) return coroutine.wrap(function() for i=1,n do coroutine.yield(i) end end) end local s=0 for i in gen(200) do s=s+i end "
 "local co=coroutine.create(function() error('x',0) end) local ok,e=coroutine.resume(co) return s..tostring(ok)..e..coroutine.status(co)", "20100falsexdead"},
{"meta", "local V={} V.__index=V V.__add=function(a,b) return setmetatable({x=a.x+b.x},V) end V.__eq=function(a,b) return a.x==b.x end V.__lt=function(a,b) return a.x<b.x end "
 "V.__call=function(s,k) return s.x*k end V.__tostring=function(s) return 'V'..s.x end V.__len=function() return 7 end V.__concat=function(a,b) return 'cat' end "
 "local a,b=setmetatable({x=1},V),setmetatable({x=2},V) return tostring(a+b)..tostring(a<b)..tostring(a==b)..(a+b)(5)..#a..(a..b)", "V3truefalse157cat"},
{"closures", "local fs={} for i=1,10 do local k=i*i fs[i]=function(d) k=k+d return k end end local s=0 for r=1,3 do for i=1,10 do s=s+fs[i](r) end end return tostring(s)", "1255"},
{"floats", "local s=0.0 for i=1,1000 do s=s+math.sin(i)*math.cos(i/3)+math.sqrt(i)/i+i^0.5 end local r={('%.14g'):format(s)} for _,v in ipairs{0.1,1e15,1e16,-0.0,1/0,-1/0,2^63,123456.789} do r[#r+1]=tostring(v) end "
 "return table.concat(r,' ')", "21160.027698255 0.1 1e+15 1e+16 -0.0 inf -inf 9.2233720368548e+18 123456.789"},
{"numbers", "local r={} for _,s in ipairs{'10','0x1F','1e2',' 5 ','0x.8p1','9223372036854775807','9223372036854775808','1e','','-0x10'} do local n=tonumber(s) r[#r+1]=tostring(n)..(math.type(n) or '') end "
 "r[#r+1]=tostring(3|0) r[#r+1]=math.tointeger(3.0) r[#r+1]=tostring(1<1.5) r[#r+1]=tostring(math.maxinteger+0.0==2^63) r[#r+1]=tostring(math.maxinteger<2^63) return table.concat(r,' ')",
 "10integer 31integer 100.0float 5integer 1.0float 9223372036854775807integer 9.2233720368548e+18float nil nil -16integer 3 3 true true true"},
{"tables", "local t={} for i=1,500 do t[i]=i t['k'..i]=i end for i=1,500,2 do t['k'..i]=nil end table.insert(t,1,0) table.remove(t,250) local n,s=0,0 for k,v in pairs(t) do n=n+1 s=s+v end "
 "return n..' '..s..' '..#t..' '..select('#',table.unpack(t,1,100))..' '..table.concat(table.move({1,2,3},1,3,2),',')", "750 187751 500 100 1,1,2,3"},
{"gc", "local c=0 for i=1,300 do setmetatable({},{__gc=function() c=c+1 end}) local s=('x'):rep(i*7) end collectgarbage() collectgarbage() local w=setmetatable({},{__mode='k'}) for i=1,50 do w[{}]=i end "
 "collectgarbage() return c..tostring(next(w))", "300nil"},
{"patterns", "return (('key = value; a=1'):gsub('(%w+)%s*=%s*(%w+)','%2:%1'))..tostring(('f(a(b)c)d'):match('%b()'))..('THE (quick) fox'):find('%((%a+)%)')..(' trim '):match('^%s*(.-)%s*$')..('x'):byte()..utf8.char(233,8364)..#utf8.char(233,8364)",
 "value:key; 1:a(a(b)c)5trim120\xc3\xa9\xe2\x82\xac" "5"},
{"loops", "local n=0 for i=10,1,-3 do n=n+i end for x=0,1,0.1 do n=n+1 end for i=math.mininteger,math.mininteger+2 do n=n+1 end local i=0 while true do i=i+1 if i>5 then goto out end end ::out:: repeat i=i-1 until i<0 return n..' '..i", "36 -1"},
