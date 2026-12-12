%% The runtime of Luaj programs. The compiler calls these for operators and
%% built-in functions. Tables are maps, strings are binaries, nil is 'nil'.
-module(luaj).
-compile({no_auto_import, [error/1, max/2, min/2, abs/1, floor/1, ceil/1, self/0, spawn/1, size/1]}).
-export([run/1,
         index/2, setindex/3, len/1, cat/2, idiv/2, mod/2, pow/2, 'not'/1, forcont/3, iter/2, nomatch/1, badpair/1,
         print/1, write/1, tostring/1, tonumber/1, type/1, error/1, assert/1, assert/2, format/2,
         input/0, lines/1, split/2, sub/2, sub/3, chars/1, trim/1, find/2, upper/1, lower/1, byte/2, char/1,
         rep/2, startswith/2,
         insert/2, sort/1, sort/2, reverse/1, keys/1, values/1, concat/1, concat/2, contains/2, sum/1, map/2, filter/2,
         range/1, range/2, pairs/1, ipairs/1, tolist/1, fromlist/1,
         max/2, min/2, abs/1, floor/1, ceil/1, sqrt/1,
         spawn/1, send/2, self/0, sleep/1, cores/0, now/0,
         cache/0, cached/2, remember/3,
         heap/0, push/3, pop/1, size/1]).

%% ---- running a program: Mod:main(), with errors as Luaj would say them

run(Mod) ->
    Code = try Mod:main(), 0
           catch Class:Reason:Stack -> report(Class, Reason, Stack), 1
           end,
    erlang:halt(Code).

report(Class, Reason, Stack) ->
    Where = [io_lib:format("~s:~p: ", [F, L]) || {M, _, _, Info} <- Stack, not lists:member(M, [luaj, erl_eval, init]),
                                                 {file, F} <- Info, {line, L} <- Info],
    Msg = case {Class, Reason} of
        {error, {luaj, M}} -> tostring(M);
        {error, badarith} -> <<"arithmetic on something that isn't a number">>;
        {error, {badkey, K}} -> [<<"no key ">>, show(K)];
        {error, {badmap, V}} -> [<<"indexing ">>, show(V), <<", which isn't a table">>];
        {error, {badfun, V}} -> [<<"calling ">>, show(V), <<", which isn't a function">>];
        {error, {badarity, _}} -> <<"a function called with the wrong number of arguments">>;
        {error, undef} -> <<"calling a function that doesn't exist">>;
        _ -> io_lib:format("~p:~p", [Class, Reason])
    end,
    io:put_chars(standard_error, ["error: ", case Where of [W | _] -> W; [] -> "" end, Msg, "\n"]).

show(V) -> limit(tostring(V)).
limit(B) when byte_size(B) > 60 -> [binary:part(B, 0, 60), <<"...">>];
limit(B) -> B.

fail(Msg) -> erlang:error({luaj, iolist_to_binary(Msg)}).

%% ---- operators

index(T, K) when is_map(T) -> maps:get(K, T, nil);
index(B, I) when is_binary(B), is_integer(I) -> sub(B, I, I);
index(nil, K) -> fail([<<"indexing nil with ">>, show(K)]);
index(V, _) -> fail([<<"indexing ">>, show(V), <<", which isn't a table">>]).

setindex(T, K, nil) when is_map(T) -> maps:remove(K, T);
setindex(T, K, V) when is_map(T) -> T#{K => V};
setindex(nil, K, _) -> fail([<<"setting ">>, show(K), <<" in nil">>]);
setindex(V, _, _) -> fail([<<"setting a field of ">>, show(V), <<", which isn't a table">>]).

len(T) when is_map(T) -> border(T);
len(B) when is_binary(B) -> byte_size(B);
len(L) when is_list(L) -> erlang:length(L);
len(V) -> fail([<<"the length of ">>, show(V)]).

cat(A, B) -> <<(text(A))/binary, (text(B))/binary>>.
text(B) when is_binary(B) -> B;
text(N) when is_number(N) -> tostring(N);
text(V) -> fail([<<"joining ">>, show(V), <<" with ..">>]).

idiv(A, B) when is_integer(A), is_integer(B), B =/= 0 -> floor_div(A, B);
idiv(_, 0) -> fail(<<"division by zero">>);
idiv(A, B) -> erlang:floor(A / B).
floor_div(A, B) -> Q = A div B, case (A rem B =/= 0) andalso ((A < 0) =/= (B < 0)) of true -> Q - 1; false -> Q end.

mod(A, B) when is_integer(A), is_integer(B), B =/= 0 -> R = A rem B, case R =/= 0 andalso (R < 0) =/= (B < 0) of true -> R + B; false -> R end;
mod(_, 0) -> fail(<<"modulo by zero">>);
mod(A, B) -> A - erlang:floor(A / B) * B.

pow(A, B) when is_integer(A), is_integer(B), B >= 0 -> ipow(A, B, 1);
pow(A, B) -> math:pow(A, B).
ipow(_, 0, Acc) -> Acc;
ipow(A, B, Acc) when B band 1 =:= 1 -> ipow(A * A, B bsr 1, Acc * A);
ipow(A, B, Acc) -> ipow(A * A, B bsr 1, Acc).

'not'(V) -> V =:= false orelse V =:= nil.

forcont(I, Lim, Step) when Step > 0 -> I =< Lim;
forcont(I, Lim, Step) when Step < 0 -> I >= Lim;
forcont(_, _, _) -> fail(<<"a for loop's step can't be 0">>).

%% What `for` walks: a list as it is; a table's keys, or {key, value} pairs.
iter(L, _) when is_list(L) -> L;
iter(T, 1) when is_map(T) -> lists:sort(maps:keys(T));
iter(T, 2) when is_map(T) -> lists:sort(maps:to_list(T));
iter(V, _) -> fail([<<"a for loop over ">>, show(V)]).

badpair(V) -> fail([<<"a for loop with two variables needs pairs, but got ">>, show(V)]).
nomatch(V) -> fail([<<"no `when` matches ">>, show(V)]).

%% ---- values

tostring(nil) -> <<"nil">>;
tostring(B) when is_binary(B) -> B;
tostring(I) when is_integer(I) -> integer_to_binary(I);
tostring(F) when is_float(F) ->
    case F == erlang:round(F) andalso erlang:abs(F) < 1.0e15 of
        true -> <<(integer_to_binary(erlang:round(F)))/binary, ".0">>;
        false -> float_to_binary(F, [short])
    end;
tostring(A) when is_atom(A) -> atom_to_binary(A);
tostring(T) when is_map(T) ->
    N = map_size(T),
    case lists:sort(maps:keys(T)) =:= lists:seq(1, N) of
        true -> iolist_to_binary(["{", lists:join(", ", [show_in(maps:get(I, T)) || I <- lists:seq(1, N)]), "}"]);
        false -> iolist_to_binary(["{", lists:join(", ", [[key(K), " = ", show_in(V)] || {K, V} <- lists:sort(maps:to_list(T))]), "}"])
    end;
tostring(P) when is_pid(P) -> list_to_binary(pid_to_list(P));
tostring(F) when is_function(F) -> <<"function">>;
tostring(V) -> iolist_to_binary(io_lib:format("~p", [V])).
show_in(B) when is_binary(B) -> [$", B, $"];
show_in(A) when is_atom(A), A =/= nil, A =/= true, A =/= false -> [$:, atom_to_binary(A)];
show_in(V) -> tostring(V).
key(A) when is_atom(A) -> atom_to_binary(A);
key(K) -> ["[", show_in(K), "]"].

tonumber(N) when is_number(N) -> N;
tonumber(B) when is_binary(B) ->
    S = string:trim(B),
    try binary_to_integer(S) catch _:_ ->
        try binary_to_float(S) catch _:_ -> nil end
    end;
tonumber(_) -> nil.

type(nil) -> <<"nil">>;
type(B) when is_boolean(B) -> <<"boolean">>;
type(N) when is_number(N) -> <<"number">>;
type(B) when is_binary(B) -> <<"string">>;
type(T) when is_map(T) -> <<"table">>;
type(F) when is_function(F) -> <<"function">>;
type(P) when is_pid(P) -> <<"process">>;
type(A) when is_atom(A) -> <<"atom">>;
type(_) -> <<"erlang">>.

error(Msg) -> erlang:error({luaj, tostring(Msg)}).
assert(V) -> assert(V, <<"assertion failed!">>).
assert(V, Msg) -> case 'not'(V) of true -> erlang:error({luaj, tostring(Msg)}); false -> V end.

%% format("%d items, %s", n, s): %d %s %f %x %%, with widths such as %5d or %-8s
format(F, Args) -> iolist_to_binary(fmt(text(F), list(Args))).
fmt(<<"%%", R/binary>>, A) -> [$% | fmt(R, A)];
fmt(<<"%", R/binary>>, A) ->
    {Spec, Rest} = spec(R, <<>>),
    case A of
        [V | More] -> [conv(Spec, V) | fmt(Rest, More)];
        [] -> fail(<<"format needs more values">>)
    end;
fmt(<<C, R/binary>>, A) -> [C | fmt(R, A)];
fmt(<<>>, []) -> [];
fmt(<<>>, _) -> fail(<<"format got more values than it uses">>).
spec(<<C, R/binary>>, S) when C =:= $s; C =:= $d; C =:= $f; C =:= $x -> {{S, C}, R};
spec(<<C, R/binary>>, S) -> spec(R, <<S/binary, C>>);
spec(<<>>, _) -> fail(<<"the format ends in the middle of a %">>).
conv({Flags, C}, V) ->
    Left = binary:match(Flags, <<"-">>) =/= nomatch,
    Zero = binary:first(<<Flags/binary, " ">>) =:= $0,
    {W, P} = case binary:split(binary:replace(Flags, [<<"-">>], <<>>, [global]), <<".">>) of
        [Wb] -> {num(Wb), -1};
        [Wb, Pb] -> {num(Wb), num(Pb)}
    end,
    S = case C of
        $s -> tostring(V);
        $d -> integer_to_binary(erlang:round(V));
        $x -> string:lowercase(integer_to_binary(erlang:round(V), 16));
        $f -> float_to_binary(float(V), [{decimals, if P < 0 -> 6; true -> P end}])
    end,
    Pad = binary:copy(if Zero, not Left -> <<"0">>; true -> <<" ">> end, erlang:max(0, W - byte_size(S))),
    if Left -> [S, Pad]; true -> [Pad, S] end.
num(<<>>) -> 0;
num(B) -> binary_to_integer(B).

%% ---- text

print(Args) -> io:put_chars([lists:join("\t", [tostring(V) || V <- list(Args)]), "\n"]), nil.
write(Args) -> io:put_chars([tostring(V) || V <- list(Args)]), nil.

input() -> ok = io:setopts(standard_io, [binary]), read_all([]).
read_all(Acc) ->
    case file:read(standard_io, 1 bsl 20) of
        {ok, Data} -> read_all([Data | Acc]);
        eof -> iolist_to_binary(lists:reverse(Acc))
    end.

lines(B) -> fromlist(binary:split(text(B), [<<"\r\n">>, <<"\n">>], [global])).
split(B, <<>>) -> chars(B);
split(B, Sep) -> fromlist(binary:split(text(B), text(Sep), [global])).
chars(B) -> fromlist([<<C>> || <<C>> <= text(B)]).
trim(B) -> string:trim(text(B)).
upper(B) -> string:uppercase(text(B)).
lower(B) -> string:lowercase(text(B)).
startswith(B, P) -> binary:longest_common_prefix([text(B), text(P)]) =:= byte_size(P).
rep(B, N) -> binary:copy(text(B), N).
char(N) -> <<N>>.
byte(B, I) -> case sub(B, I, I) of <<C>> -> C; _ -> nil end.
find(B, P) -> case binary:match(text(B), text(P)) of {At, _} -> At + 1; nomatch -> nil end.

%% Lua's sub: 1-based, both ends included, negative counts from the end
sub(B, I) -> sub(B, I, -1).
sub(B0, I, J) ->
    B = text(B0), N = byte_size(B),
    From = if I < 0 -> erlang:max(N + I + 1, 1); I =:= 0 -> 1; true -> I end,
    To = if J < 0 -> N + J + 1; J > N -> N; true -> J end,
    if From > To -> <<>>; true -> binary:part(B, From - 1, To - From + 1) end.

%% ---- tables as arrays: keys 1..n

%% Lua's #t: the n where t[n] isn't nil and t[n + 1] is. When every key is
%% 1..size that's the size, so check that first.
border(T) ->
    N = map_size(T),
    case N =:= 0 orelse (is_map_key(N, T) andalso not is_map_key(N + 1, T)) of
        true -> N;
        false -> count_from(T, 1)
    end.
count_from(T, I) -> case is_map_key(I, T) of true -> count_from(T, I + 1); false -> I - 1 end.

list(T) when is_map(T) -> [maps:get(I, T) || I <- lists:seq(1, border(T))];
list(L) when is_list(L) -> L.
tolist(T) -> list(T).
fromlist(L) -> maps:from_list(lists:zip(lists:seq(1, erlang:length(L)), L)).

insert(T, V) when is_map(T) -> T#{border(T) + 1 => V};
insert(V, _) -> fail([<<"inserting into ">>, show(V), <<", which isn't a table">>]).
sort(T) -> fromlist(lists:sort(list(T))).
sort(T, Less) -> fromlist(lists:sort(fun(A, B) -> not 'not'(Less(A, B)) end, list(T))).
reverse(T) -> fromlist(lists:reverse(list(T))).
keys(T) -> fromlist(lists:sort(maps:keys(T))).
values(T) -> fromlist([V || {_, V} <- lists:sort(maps:to_list(T))]).
concat(T) -> concat(T, <<>>).
concat(T, Sep) -> iolist_to_binary(lists:join(text(Sep), [text(V) || V <- list(T)])).
contains(T, V) -> lists:member(V, maps:values(T)).
sum(T) -> lists:sum(list(T)).
map(T, F) -> fromlist([F(V) || V <- list(T)]).
filter(T, F) -> fromlist([V || V <- list(T), not 'not'(F(V))]).
range(N) -> range(1, N).
range(A, B) -> fromlist(lists:seq(A, B)).
pairs(T) -> T.
ipairs(T) -> L = list(T), lists:zip(lists:seq(1, erlang:length(L)), L).

max(A, B) -> erlang:max(A, B).
min(A, B) -> erlang:min(A, B).
abs(A) -> erlang:abs(A).
floor(A) -> erlang:floor(A).
ceil(A) -> erlang:ceil(A).
sqrt(A) -> math:sqrt(A).

%% ---- processes

spawn(F) -> erlang:spawn_link(F).
send(Pid, Msg) -> erlang:send(Pid, Msg), Msg.
self() -> erlang:self().
sleep(Ms) -> timer:sleep(Ms), nil.
cores() -> erlang:system_info(schedulers_online).
now() -> erlang:monotonic_time(millisecond).

%% A cache any process can read and write: an ETS table.
cache() -> ets:new(luaj_cache, [set, public, {read_concurrency, true}, {write_concurrency, true}]).
cached(C, K) -> case ets:lookup(C, K) of [{_, V}] -> V; [] -> nil end.
remember(C, K, V) -> ets:insert(C, {K, V}), V.

%% A priority queue: push(h, priority, value) gives a new heap, and pop(h)
%% gives {priority, value, rest}, or nil when it's empty.
heap() -> gb_trees:empty().
push(H, P, V) ->
    case gb_trees:lookup(P, H) of
        {value, Vs} -> gb_trees:update(P, [V | Vs], H);
        none -> gb_trees:insert(P, [V], H)
    end.
pop(H) ->
    case gb_trees:is_empty(H) of
        true -> nil;
        false ->
            {P, [V | Vs], H2} = gb_trees:take_smallest(H),
            #{1 => P, 2 => V, 3 => case Vs of [] -> H2; _ -> gb_trees:insert(P, Vs, H2) end}
    end.
size(H) -> lists:sum([erlang:length(Vs) || Vs <- gb_trees:values(H)]).
