# Ractor - Ruby's Actor-like concurrency abstraction

Ractors are designed to provide parallel execution of Ruby code without thread-safety concerns.

The Ractor API is still experimental and may change in future versions.

## Summary

### Multiple Ractors in a ruby process

You can create multiple Ractors which can run ruby code in parallel with each other.

* `Ractor.new{ expr }` creates a new Ractor and `expr` can run in parallel with other ractors on a multi-core computer.
* Ruby processes start with one ractor (called the *main ractor*).
* If the main ractor terminates, all other ractors receive termination requests, similar to how threads behave.
* Each Ractor contains one or more `Thread`s.
  * Threads within the same ractor share a ractor-wide global lock (GVL in MRI terminology), so they can't run in parallel with each other (without releasing the GVL explicitly in C extensions). Threads in different ractors can run in parallel.
  * The overhead of creating a ractor is slightly above the overhead of creating a thread.

### Limited sharing between Ractors

Ractors don't share all objects, unlike threads which can access any object other than objects stored in another thread's thread-locals.

* Most objects are *unshareable objects*. Unshareable objects can only be used by the ractor that instantiated them, so you don't need to worry about thread-safety issues resulting from using the object concurrently across ractors.
* Some objects are *shareable objects*. Here is an incomplete list to give you an idea:
  * `i = 123`: All `Integer`s are shareable.
  * `s = "str".freeze`: Frozen strings are shareable if they have no instance variables that refer to unshareable objects.
  * `a = [1, [2], 3].freeze`: `a` is not a shareable object because `a` refers to the unshareable object `[2]` (this Array is not frozen).
  * `h = {c: Object}.freeze`: `h` is shareable because `Symbol`s and `Class`es are shareable, and the Hash is frozen.
  * Class/Module objects are always shareable, even if they refer to unshareable objects.
  * Special shareable objects
    * Ractor objects themselves are shareable.
    * And more...

### Communication between Ractors with `Ractor::Port`

Ractors communicate with each other and synchronize their execution by exchanging messages. The `Ractor::Port` class provides this communication mechanism.

```ruby
port = Ractor::Port.new

Ractor.new port do |port|
  # Other ractors can send to the port
  port << 42
end

port.receive # get a message from the port. Only the ractor that created the Port can receive from it.
#=> 42
```

All Ractors have a default port, which `Ractor#send`, `Ractor.receive` (etc) will use.

### Copy & Move semantics when sending objects

To send unshareable objects to another ractor, objects are either copied or moved.

* Copy: deep-copies the object to the other ractor. The unshareable objects in the graph are copied; shareable objects in it are passed by reference.
* Move: moves membership to another ractor.
  * The sending ractor can not access the moved object after it moves.
  * There is a guarantee that only one ractor can access an unshareable object at once.

### Thread-safety

Ractors help to write thread-safe, concurrent programs. They allow sharing of data only through explicit message passing for
unshareable objects. Shareable objects are guaranteed to work correctly across ractors, even if the ractors are running in parallel.
This guarantee, however, only applies across ractors. You still need to use `Mutex`es and other thread-safety tools within a ractor if
you're using multiple ruby `Thread`s.

  * Most objects are unshareable. You can't create data-races across ractors due to the inability to use these objects across ractors.
  * Shareable objects are protected by locks (or otherwise don't need to be) so they can be used by more than one ractor at once.

## Creation and termination

### `Ractor.new`

* `Ractor.new { expr }` creates a Ractor.

```ruby
# Ractor.new with a block creates a new Ractor
r = Ractor.new do
  # This block can run in parallel with other ractors
end

# You can name a Ractor with a `name:` argument.
r = Ractor.new name: 'my-first-ractor' do
end

r.name #=> 'my-first-ractor'
```

### Block isolation

The Ractor executes `expr` in the given block.
The given block will be isolated from its outer scope. To prevent sharing unshareable objects between ractors, `self` and other information is isolated from the block, and the block may only read outer variables which are never reassigned and refer to shareable objects.

This isolation occurs at Ractor creation time (when `Ractor.new` is called). If the given block is not able to be isolated because of outer variables, an error will be raised.

```ruby
begin
  a = []
  r = Ractor.new do
    a #=> Ractor::IsolationError because this block accesses outer variable `a`, which refers to an unshareable object.
  end
  r.join # wait for ractor to finish
rescue Ractor::IsolationError
end
```

* The `self` of the given block is the `Ractor` object itself.

```ruby
r = Ractor.new do
  p self.class #=> Ractor
  self.object_id
end
r.value == self.object_id #=> false
```

Arguments passed to `Ractor.new()` become block parameters for the given block. However, Ruby does not pass the objects themselves, but sends them as messages (see below for details).

```ruby
r = Ractor.new 'ok' do |msg|
  msg #=> 'ok'
end
r.value #=> 'ok'
```

```ruby
# similar to the last example
r = Ractor.new do
  msg = Ractor.receive
  msg
end
r.send 'ok'
r.value #=> 'ok'
```

### The execution result of the given block

The return value of the given block becomes an outgoing message (see below for details).

```ruby
r = Ractor.new do
  'ok'
end
r.value #=> `ok`
```

An error in the given block will be propagated to the consumer of the outgoing message.

```ruby
r = Ractor.new do
  raise 'ok' # exception will be transferred to the consumer
end

begin
  r.value
rescue Ractor::RemoteError => e
  e.cause.class   #=> RuntimeError
  e.cause.message #=> 'ok'
  e.ractor        #=> r
end
```

## Communication between Ractors

Communication between ractors is achieved by sending and receiving messages. There are two ways to communicate:

* (1) Sending and receiving messages via `Ractor::Port`
* (2) Using shareable container objects. For example, the Ractor::TVar gem ([ko1/ractor-tvar](https://github.com/ko1/ractor-tvar))

Users can control program execution timing with (1), but should not control with (2) (only perform critical sections).

For sending and receiving messages, these are the fundamental APIs:

* send/receive via `Ractor::Port`.
    * `Ractor::Port#send(obj)` (`Ractor::Port#<<(obj)` is an alias) sends a message to the port. Ports are connected to an infinite size incoming queue so sending will never block the caller.
    * `Ractor::Port#receive` dequeues a message from its own incoming queue. If the incoming queue is empty, `Ractor::Port#receive` will block the execution of the current Thread until a message is sent. Only the ractor that created the port can receive from it.
    * `Ractor::Port#receive(timeout: sec)` gives up after `sec` seconds and returns `nil`.
    * `Ractor#send` and `Ractor.receive` use ports (their default port, `Ractor#default_port`) internally, so are conceptually similar to the above. `Ractor.receive` also accepts `timeout:`.
* You can close a `Ractor::Port` by `Ractor::Port#close`. A port can only be closed by the ractor that created it.
    * If a port is closed, you can't `send` to it. Doing so raises `Ractor::ClosedError`.
    * When a ractor is terminated, the ractor's ports are automatically closed.
* You can wait for a ractor's termination with `Ractor#join`, and receive its return value with `Ractor#value`. These are similar to `Thread#join` and `Thread#value`. `Ractor#alive?` tells whether the ractor is still running.

There are 3 ways to send an object as a message:

1) Send a reference: sending a shareable object sends only a reference to the object (fast).

2) Copy an object: sending an unshareable object through copying it deeply (can be slow). Note that you can not send an object this way which does not support deep copy: see "Send a message by copying" below.

3) Move an object: sending an unshareable object across ractors with a membership change. The sending Ractor can not access the moved object after moving it, otherwise an exception will be raised. Implementation note: `T_DATA` objects (objects implemented in C, such as `Time` or `StringIO`) can not be moved.

You can choose between "Copy" and "Move" by the `move:` keyword, `Ractor#send(obj, move: true/false)`. The default is `false` ("Copy"). A shareable object is always sent by reference, whatever `move:` says.

### Wait for multiple Ractors with `Ractor.select`

You can wait for messages on multiple ports at once.
The return value of `Ractor.select()` is `[port, msg]` where `port` is a ready port and `msg` is the received message.
Like `Ractor::Port#receive`, `Ractor.select` only accepts ports created by the current ractor.

To make it convenient, `Ractor.select` can also accept ractors. In this case, it waits for their termination.
The return value of `Ractor.select()` is `[r, msg]` where `r` is a terminated Ractor and `msg` is the value of the ractor's block.
If that ractor terminated with an exception, `Ractor.select` raises `Ractor::RemoteError` as `Ractor#value` does.

With `timeout: sec`, `Ractor.select` returns `nil` if nothing is ready within `sec` seconds.

If one of the given ports is closed and has no message left, `Ractor.select` raises `Ractor::ClosedError`, even if another port has a message (that message stays queued for the next call).

Wait for a single ractor (same as `Ractor#value`):

```ruby
r1 = Ractor.new{'r1'}

r, obj = Ractor.select(r1)
r == r1 and obj == 'r1' #=> true
```

Wait for two ractors:

```ruby
r1 = Ractor.new{'r1'}
r2 = Ractor.new{'r2'}
rs = [r1, r2]
values = []

while rs.any?
  r, obj = Ractor.select(*rs)
  rs.delete(r)
  values << obj
end

values.sort == ['r1', 'r2'] #=> true
```

NOTE: Using `Ractor.select()` on a very large number of ractors has the same issue as `select(2)` currently.

### Closing ports

* `Ractor::Port#close` closes the port (similar to `Queue#close`).
  * `port.send(obj)` will raise `Ractor::ClosedError` when the port is closed.
  * When the queue connected to the port is empty and port is closed, `Ractor::Port#receive` raises `Ractor::ClosedError`. If the queue is not empty, it dequeues an object without exceptions.
  * `Ractor::Port#closed?` tells whether the port is closed.
* When a Ractor terminates, the ports are closed automatically.

A ractor's value can be taken only once. The first ractor which calls `Ractor#value` takes it, and becomes the only ractor allowed to take it.

```ruby
r = Ractor.new do
  'finish'
end
r.join  # success (wait for the termination)
r.value # success (will return 'finish')

begin
  r.value
rescue Ractor::Error => e
  e.message #=> "The value was already taken"
end

# Another ractor can not take it either
Ractor.new r do |r|
  r.value
rescue Ractor::Error => err
  err.message #=> "Only the successor ractor can take a value"
end.value
```

Example (try to send to closed port):

```ruby
r = Ractor.new do
end

r.join # wait for termination, closes default port

begin
  r.send(1)
rescue Ractor::ClosedError
  'ok'
end
```

### Send a message by copying

`Ractor::Port#send(obj)` copies `obj` deeply if `obj` is an unshareable object.

```ruby
obj = 'str'.dup
r = Ractor.new obj do |msg|
  # return received msg's object_id
  msg.object_id
end

obj.object_id == r.value #=> false
```

How an object is copied depends on the implementation. Some objects, such as `Thread` objects, can not be copied, and sending them raises an exception.

```ruby
obj = Thread.new{}
begin
  Ractor.new obj do |msg|
    msg
  end
rescue Ractor::Error => e
  e.message #=> "can not copy Thread object."
end
```

### Send a message by moving

`Ractor::Port#send(obj, move: true)` moves `obj` to the destination Ractor.
If the source ractor uses the moved object (for example, calls a method like `obj.foo()`), it will raise an error.

```ruby
r = Ractor.new do
  obj = Ractor.receive
  obj << ' world'
end

str = 'hello'.dup
r.send str, move: true
# str is now moved, and accessing str from this ractor is prohibited
modified = r.value #=> 'hello world'


begin
  # Error because it uses moved str.
  str << ' exception' # raise Ractor::MovedError
rescue Ractor::MovedError
  modified #=> 'hello world'
end
```

Strings, Arrays, Hashes, Structs, `MatchData`, `IO` and plain objects can be moved. Objects implemented in C (`T_DATA`) can not, even if they can be copied, and an exception will be raised.

```ruby
r = Ractor.new do
  Ractor.receive
end

begin
  r.send(Time.now, move: true)
rescue Ractor::Error => e
  e.message #=> "can not move a Time object"
end
```

Once an object has been moved, the source object's class is changed to `Ractor::MovedObject`.

### Shareable objects

The following is an inexhaustive list of shareable objects:

* `Integer`, `Float`, `Complex`, `Rational`
* `Symbol`, frozen `String` objects that don't refer to unshareables, `true`, `false`, `nil`
* `Regexp` objects, if they have no instance variables or their instance variables refer only to shareables
* `Range` objects whose endpoints are shareable
* Frozen objects (including frozen Arrays, Hashes, Structs and `Data` instances) that refer only to shareables
* `Class` and `Module` objects
* Procs made with `Ractor.shareable_proc` or `Ractor.shareable_lambda` (see "Shareable procs" below)
* `Ractor`, `Ractor::Port` and other special objects which deal with synchronization

To make objects shareable, `Ractor.make_shareable(obj)` is provided. It tries to make the object shareable by freezing `obj` and recursively traversing its references to freeze them all. This method accepts the `copy:` keyword (default value is false). `Ractor.make_shareable(obj, copy: true)` tries to make a deep copy of `obj` and make the copied object shareable. `Ractor.make_shareable(copy: false)` has no effect on an already shareable object. If the object cannot be made shareable, a `Ractor::Error` exception will be raised.

## Language changes to limit sharing between Ractors

To isolate unshareable objects across ractors, we introduced additional language semantics for multi-ractor Ruby programs.

These semantics apply to every program, but a program which only runs on the main ractor does not observe them: it behaves as before.

### Class and module ownership

Classes and modules are shareable objects: every ractor sees the same class/module, with the same methods and constants.

Since Ruby 4.1, every class/module also records the Ractor that created it as its *owner*. Only the owner Ractor can modify the class/module: other Ractors can not add methods, constants or instance variables to it, for example. Reading (calling methods, instantiating, reading constants and instance variables, subclassing, and so on) is allowed from any Ractor as before.

Ownership bounds *who may write* a class/module, not *what readers may see*. Reads are not synchronized and a class modification is not atomic, so a non-owner Ractor can still observe a class/module while its owner is modifying it: after the first `def` of a `class ... end` body but before the second, or while `include`/`prepend` is rewiring the ancestor chain. What ownership guarantees is a single writer per class/module, not a consistent view for readers.

That single writer is not always the class's own owner. `M.include(N)` and `M.prepend(N)` rewire the ancestor chain of every class that already includes `M`, whoever owns those classes: modifying `M` is `M`'s owner's right, and a class which includes a module created by another Ractor accepts that. So a class is written by its own owner and by the owners of the modules it includes.

All classes/modules defined at boot or by code run by the main Ractor (including `require`d libraries) are owned by the main Ractor, so non-main ractors can not monkey-patch them:

```ruby
r = Ractor.new do
  class String            # reopening itself is harmless, but...
    def foo; end          # ...defining a method on a class created by
  end                     # another Ractor raises
end
begin
  r.join
rescue Ractor::RemoteError => e
  e.cause.message #=> "can not modify String because it is created by another Ractor"
end
```

In exchange, a Ractor can fully use the classes/modules it created itself, including things which were previously allowed only on the main Ractor:

```ruby
Ractor.new do
  k = Class.new do
    def hello = "hello"
  end
  k.const_set(:CONST, [1, 2, 3])       # even unshareable constant values
  k.instance_variable_set(:@iv, [4, 5]) # even unshareable ivar values
  k.new.hello
end.value #=> "hello"
```

Notes:

* A singleton class (and a metaclass) is owned by the owner of the object it is attached to, not by the Ractor which happened to trigger its lazy creation. So `def C.foo` is allowed exactly for the owner of `C`. A shareable object belongs to no single Ractor, so the singleton class of one is owned by the main Ractor.
* Classes/modules whose owner Ractor has terminated become permanently read-only for every Ractor.
* Since defining a constant in a class/module created by another Ractor is prohibited, a non-main Ractor can not define a top-level class name (it would write a constant into `Object`). Define classes under your own namespace instead: `m = Module.new; m.const_set(:Foo, Class.new)`.
* Copying a class/module created by another Ractor with `Class#dup`/`Object#clone` is prohibited and raises `Ractor::IsolationError`.
* `Ractor#send(obj, move: true)` does not hand the singleton class of `obj` over: like a copy, the moved object arrives without its singleton methods and without the modules it was extended with. The receiver can define singleton methods on it anew.
* `require` and `load` run on the main Ractor whichever Ractor calls them, so the classes a file defines are owned by the main Ractor.

### Global variables

Only the main Ractor can access global variables, even if their values are shareable.

```ruby
$gv = 1
r = Ractor.new do
  $gv
end

begin
  r.join
rescue Ractor::RemoteError => e
  e.cause.class   #=> Ractor::IsolationError
  e.cause.message #=> 'can not access global variable $gv from non-main Ractor'
end
```

Some special global variables can be used from any ractor:

* `$stdin`, `$stdout` (`$>`), `$stderr`, `$VERBOSE` and `$DEBUG` are local to each ractor. See [[Bug #17268]](https://bugs.ruby-lang.org/issues/17268) for more details.
* Variables which are already local to a frame or a thread, such as `$~`, `$_`, `$!` and `$?`, work as usual.
* `$/` and `$$` can be read.

Other special global variables, such as `$0`, `$LOAD_PATH`, `$LOADED_FEATURES` and `$,`, are only for the main ractor.

The flags of `Warning[]` and `Warning[]=` are also local to each ractor. A new ractor starts with the flags of the ractor that created it, like `$VERBOSE`.

### Instance variables of shareable objects

Instance variables of classes/modules can be accessed from non-owner ractors only if their values are shareable objects.

```ruby
class C
  @iv = 1
end

r = Ractor.new do
  class C
    @iv
  end
end
r.value #=> 1
```

Otherwise, only the owner Ractor can access instance variables of classes/modules. Setting them is prohibited for non-owner ractors regardless of the value.

```ruby
class C
  @iv = [] # unshareable object
end

Ractor.new do
  class C
    begin
      p @iv
    rescue Ractor::IsolationError
      p $!.message
      #=> "can not get unshareable values from instance variables of classes/modules created by another Ractor (@iv from C)"
    end

    begin
      @iv = 42
    rescue Ractor::IsolationError
      p $!.message
      #=> "can not set instance variables of classes/modules created by another Ractor (@iv from C)"
    end
  end
end.join
```

Other shareable objects can not have their instance variables set at all, even by the main Ractor. Most of them are frozen, so setting raises `FrozenError`; special shareable objects which are not frozen, such as `Ractor` objects, raise `Ractor::IsolationError`.

```ruby
shared = Ractor.new{}

begin
  shared.instance_variable_set(:@iv, 'str')
rescue Ractor::IsolationError => e
  e.message #=> "can't modify instance variables of a shareable Ractor"
end
```

### Class variables

A class variable is shared across the whole inheritance chain, and the class it is actually stored in can change over time (a subclass's definition can be taken over by an ancestor). The Ractor that decides access is therefore the owner of the class the variable is *stored in*, not of the receiver it was looked up through. Only that Ractor can write the variable, and only that Ractor can read a value which is not shareable.

```ruby
class C
  @@cv = 'str' # unshareable object
end

Ractor.new do
  class C
    begin
      p @@cv # stored in C, which is owned by the main Ractor
    rescue Ractor::IsolationError
      p $!.message
      #=> "can not read non-shareable class variable @@cv of C, which was created by another Ractor"
    end
  end
end.join
```

A Ractor has full use of the class variables of the classes it created itself:

```ruby
Ractor.new do
  k = Class.new
  k.class_variable_set(:@@count, 'not shareable')
  k.class_variable_get(:@@count)
end.value #=> "not shareable"
```

### Constants

Only the owner Ractor of the class/module the constant is defined in can read constants which refer to an unshareable object.

```ruby
class C
  CONST = 'str'.dup
end
r = Ractor.new do
  C::CONST
end
begin
  r.join
rescue => e
  e.class #=> Ractor::IsolationError
end
```

Defining constants in a class/module created by another Ractor is prohibited, regardless of the value. The owner can define constants with any values, but constants which refer to unshareable objects can only be read back by the owner.

```ruby
class C
end
r = Ractor.new do
  C::CONST = 'str'.dup
end
begin
  r.join
rescue => e
  e.class #=> Ractor::IsolationError
end
```

When creating/updating a library to support ractors, constants should only refer to shareable objects if they are to be used by non-main ractors.

```ruby
TABLE = {a: 'ko1', b: 'ko2', c: 'ko3'}
```

In this case, `TABLE` refers to an unshareable Hash object. In order for other ractors to use `TABLE`, we need to make it shareable. We can use `Ractor.make_shareable()` like so:

```ruby
TABLE = Ractor.make_shareable( {a: 'ko1', b: 'ko2', c: 'ko3'} )
```

To make it easy, Ruby 3.0 introduced a new `shareable_constant_value` file directive.

```ruby
# shareable_constant_value: literal

TABLE = {a: 'ko1', b: 'ko2', c: 'ko3'}
#=> Same as: TABLE = Ractor.make_shareable( {a: 'ko1', b: 'ko2', c: 'ko3'} )
```

The `shareable_constant_value` directive accepts the following modes (descriptions use the example: `CONST = expr`):

* none: Do nothing. Same as: `CONST = expr`
* literal:
  * if `expr` consists of literals, replaced to `CONST = Ractor.make_shareable(expr)`.
  * otherwise: replaced to `CONST = expr.tap{|o| raise unless Ractor.shareable?(o)}`.
* experimental_everything: replaced to `CONST = Ractor.make_shareable(expr)`.
* experimental_copy: replaced to `CONST = Ractor.make_shareable(expr, copy: true)`.

Except for the `none` mode (default), it is guaranteed that these constants refer only to shareable objects.

See [syntax/comments.rdoc](../syntax/comments.rdoc) for more details.

### Shareable procs

Procs and lambdas are unshareable objects, even when they are frozen. To create a shareable Proc, you must use `Ractor.shareable_proc { expr }`. Much like during Ractor creation, the proc's block is isolated from its outer environment, so it may only read outer variables which are never reassigned and refer to shareable objects. `self` is also changed within the Proc to be `nil` by default, although a `self:` keyword can be provided if you want to customize the value to a different shareable object.

```ruby
p = Ractor.shareable_proc { p self }
p.call #=> nil
```

```ruby
begin
  a = []
  pr = Ractor.shareable_proc { p a }
  pr.call # never gets here
rescue Ractor::IsolationError
end
```

In order to dynamically define a method with `Module#define_method` that can be used from different ractors, you must define it with a shareable proc. Alternatively, you can use `Module#class_eval` or `Module#module_eval` with a String. Even though the shareable proc's `self` is initially bound to `nil`, `define_method` will bind `self` to the correct value in the method.

```ruby
class A
  define_method(:testing, Ractor.shareable_proc { p self })
end
Ractor.new do
  a = A.new
  a.testing #=> #<A:0x0000000101acfe10>
end.join
```

This isolation must be done to prevent the method from accessing and assigning captured outer variables across ractors.

### Ractor-local storage

You can store any object (even unshareables) in ractor-local storage.

```ruby
r = Ractor.new do
  values = []
  Ractor[:threads] = []
  3.times do |i|
    Ractor[:threads] << Thread.new do
      values << [Ractor.receive, i+1] # Ractor.receive blocks the current thread in the current ractor until it receives a message
    end
  end
  Ractor[:threads].each(&:join)
  values
end

r << 1
r << 2
r << 3
r.value #=> [[1,1],[2,2],[3,3]] (the order can change with each run)
```

`Ractor.store_if_absent(key) { init }` sets the value only if the key is not set yet, and returns the stored value. The block runs at most once per ractor even if several threads call it at the same time.

## Examples

### Traditional Ring example in Actor-model

```ruby
RN = 1_000
CR = Ractor.current

r = Ractor.new do
  p Ractor.receive
  CR << :fin
end

RN.times{
  r = Ractor.new r do |next_r|
    next_r << Ractor.receive
  end
}

p :setup_ok
r << 1
p Ractor.receive
```

### Fork-join

```ruby
def fib n
  if n < 2
    1
  else
    fib(n-2) + fib(n-1)
  end
end

RN = 10
rs = (1..RN).map do |i|
  Ractor.new i do |i|
    [i, fib(i)]
  end
end

until rs.empty?
  r, v = Ractor.select(*rs)
  rs.delete r
  p answer: v
end
```

### Worker pool

(1) One ractor has a pool

```ruby
require 'prime'

N = 1000
RN = 10

# make RN workers
workers = (1..RN).map do
  Ractor.new do |; result_port|
    loop do
      n, result_port = Ractor.receive
      result_port << [n, n.prime?, Ractor.current]
    end
  end
end

result_port = Ractor::Port.new
results = []

(1..N).each do |i|
  if workers.empty?
    # receive a result
    n, result, w = result_port.receive
    results << [n, result]
  else
    w = workers.pop
  end

  # send a task to the idle worker ractor
  w << [i, result_port]
end

# receive a result
while results.size != N
  n, result, _w = result_port.receive
  results << [n, result]
end

pp results.sort_by{|n, result| n}
```

### Pipeline

```ruby
# pipeline with send/receive

r3 = Ractor.new Ractor.current do |cr|
  cr.send Ractor.receive + 'r3'
end

r2 = Ractor.new r3 do |r3|
  r3.send Ractor.receive + 'r2'
end

r1 = Ractor.new r2 do |r2|
  r2.send Ractor.receive + 'r1'
end

r1 << 'r0'
p Ractor.receive #=> "r0r1r2r3"
```

### Supervise

A supervisor watches ractors with `Ractor#monitor` and restarts the ones which terminated by an exception.

```ruby
# ring example with a supervisor and restart

def make_ractor(nxt, i, monitor_port)
  r = Ractor.new nxt, i do |nxt, i|
    loop do
      msg = Ractor.receive
      raise "r#{i} got #{msg}" if /e/ =~ msg
      nxt << msg + "r#{i}"
    end
  end
  r.monitor(monitor_port)
  r
end

result_port = Ractor::Port.new
monitor_port = Ractor::Port.new

# rs[k] runs as "r#{k+1}" and forwards to rs[k-1] (rs[0] forwards to result_port)
rs = []
(1..10).each do |i|
  rs << make_ractor(rs.last || result_port, i, monitor_port)
end

rs.last << 'r0'
p result_port.receive #=> "r0r10r9r8r7r6r5r4r3r2r1"

rs.last << 'e0' # error causing message: r10 terminates by an exception
r, status = monitor_port.receive
p status #=> :aborted

# restart the terminated ractor
k = rs.index(r)
rs[k] = make_ractor(k == 0 ? result_port : rs[k - 1], k + 1, monitor_port)

rs.last << 'x0'
p result_port.receive #=> "x0r10r9r8r7r6r5r4r3r2r1"
```
