# frozen-string-literal: true

# Ractor.new creates a new \Ractor, which can run in parallel with other ractors.
#
#     # The simplest ractor
#     r = Ractor.new {puts "I am in Ractor!"}
#     r.join # wait for it to finish
#     # Here, "I am in Ractor!" is printed
#
# Ractors do not share all objects with each other. There are two main benefits to this: across ractors, thread-safety
# concerns such as data-races and race-conditions are not possible. The other benefit is parallelism.
#
# To achieve this, object sharing is limited across ractors.
# Unlike in threads, ractors can't access all the objects available in other ractors. For example, unshareable
# objects available through variables in the outer scope are prohibited from being used across ractors.
#
#     a = []
#     r = Ractor.new {puts "I am in Ractor! a=#{a}"}
#     # fails immediately with
#     # Ractor::IsolationError (cannot make a shareable Proc because it can refer to an unshareable instance of Array from variable 'a')
#
# The object must be explicitly shared:
#     a = []
#     r = Ractor.new(a) { |a1| puts "I am in Ractor! a=#{a1}"}
#
# On CRuby (the default implementation), the Global Virtual Machine Lock (GVL) is held per ractor, so
# ractors can run in parallel. This is unlike the situation with threads on CRuby.
#
# Instead of accessing shared state, objects should be passed to and from ractors by
# sending and receiving them as messages.
#
#     a = 1
#     r = Ractor.new do
#       a_in_ractor = receive # receive blocks the Thread until our default port gets sent a message
#       puts "I am in Ractor! a=#{a_in_ractor}"
#     end
#     r.send(a)  # pass it
#     r.join
#     # Here, "I am in Ractor! a=1" is printed
#
# In addition to that, any arguments passed to Ractor.new are passed to the block and available there
# as if received by Ractor.receive, and the last block value can be received with Ractor#value.
#
# == Shareable and unshareable objects
#
# When an object is sent to a ractor, it's important to understand whether the
# object is shareable or unshareable. Most Ruby objects are unshareable objects. Even
# frozen objects can be unshareable if they contain (through their instance variables) unfrozen
# objects.
#
# Shareable objects are those which can be used by several ractors at once without compromising
# thread-safety, for example numbers, +true+ and +false+. Ractor.shareable? allows you to check this,
# and Ractor.make_shareable tries to make the object shareable if it's not already and gives an error
# if it can't do it.
#
#     Ractor.shareable?(1)            #=> true -- numbers and other immutable basic values are shareable
#     Ractor.shareable?('foo')        #=> false, unless the string is frozen due to # frozen_string_literal: true
#     Ractor.shareable?('foo'.freeze) #=> true
#     Ractor.shareable?([Object.new].freeze) #=> false, inner object is unfrozen
#
#     ary = ['hello', 'world']
#     ary.frozen?                 #=> false
#     ary[0].frozen?              #=> false
#     Ractor.make_shareable(ary)
#     ary.frozen?                 #=> true
#     ary[0].frozen?              #=> true
#     ary[1].frozen?              #=> true
#
# When a shareable object is sent via #send, no additional processing occurs
# on it and it becomes usable by both ractors. When an unshareable object is sent, it can be
# either _copied_ or _moved_. Copying is the default, and it deep copies the non-shareable
# parts of the object's structure.
#
#     data = ['foo'.dup, 'bar'.freeze]
#     r = Ractor.new do
#       data2 = Ractor.receive
#       puts "In ractor: #{data2.object_id}, #{data2[0].object_id}, #{data2[1].object_id}"
#     end
#     r.send(data)
#     r.join
#     puts "Outside  : #{data.object_id}, #{data[0].object_id}, #{data[1].object_id}"
#
# This will output something like:
#
#     In ractor: 8, 16, 24
#     Outside  : 32, 40, 24
#
# Note that the object ids of the array and the non-frozen string inside the array have changed in
# the ractor because they are different objects. The second array's element, which is a
# shareable frozen string, is the same object.
#
# Deep copying of objects may be slow, and sometimes impossible. Alternatively, <tt>move: true</tt> may
# be used during sending. This will <em>move</em> the unshareable object to the receiving ractor, making it
# inaccessible to the sending ractor.
#
#     data = ['foo', 'bar']
#     r = Ractor.new do
#       data_in_ractor = Ractor.receive
#       puts "In ractor: #{data_in_ractor.object_id}, #{data_in_ractor[0].object_id}"
#     end
#     r.send(data, move: true)
#     r.join
#     puts "Outside: moved? #{Ractor::MovedObject === data}"
#     puts "Outside: #{data.inspect}"
#
# This will output:
#
#     In ractor: 100, 120
#     Outside: moved? true
#     test.rb:9:in 'Ractor::MovedObject#method_missing': can not send any methods to a moved object (Ractor::MovedError)
#
# Notice that even +inspect+ and more basic methods like <tt>__id__</tt> are inaccessible
# on a moved object.
#
# +Class+ and +Module+ objects are shareable and their class/module definitions are shared between ractors.
# \Ractor objects are also shareable. All operations on shareable objects are thread-safe across ractors.
# Defining mutable, shareable objects in Ruby is not possible, but C extensions can introduce them.
#
# Every class/module is owned by the ractor which created it (classes/modules defined at boot or by
# the main ractor, including by +require+d libraries, are owned by the main ractor).
# A ractor which does not own a class/module is prohibited from getting its instance variables if the
# values of the variables aren't shareable. This can occur because modules/classes are shareable, but
# they can have instance variables whose values are not. It is also prohibited from setting instance
# variables on the class/module (even if the value is shareable).
#
#     class C
#       class << self
#         attr_accessor :tricky
#       end
#     end
#
#     C.tricky = "unshareable".dup
#
#     r = Ractor.new(C) do |cls|
#       puts "I see #{cls}"
#       puts "I can't see #{cls.tricky}"
#       cls.tricky = true # doesn't get here, but this would also raise an error
#     end
#     r.join
#     # I see C
#     # can not get unshareable values from instance variables of classes/modules created by another Ractor (@tricky from C) (Ractor::IsolationError)
#
# Ractors can access constants if they are shareable. Only the ractor which owns the class/module
# the constant is defined in can access a non-shareable constant.
#
#     GOOD = 'good'.freeze
#     BAD = 'bad'.dup
#
#     r = Ractor.new do
#       puts "GOOD=#{GOOD}"
#       puts "BAD=#{BAD}"
#     end
#     r.join
#     # GOOD=good
#     # can not access non-shareable objects in constant Object::BAD of a class/module created by another Ractor. (Ractor::IsolationError)
#
#     # Consider the same C class from above
#
#     r = Ractor.new do
#       puts "I see #{C}"
#       puts "I can't see #{C.tricky}"
#     end
#     r.join
#     # I see C
#     # can not get unshareable values from instance variables of classes/modules created by another Ractor (@tricky from C) (Ractor::IsolationError)
#
# See also the description of <tt># shareable_constant_value</tt> pragma in
# {Comments syntax}[rdoc-ref:syntax/comments.rdoc] explanation.
#
# == Ractors vs threads
#
# Each ractor has its own main Thread. New threads can be created from inside ractors
# (and, on CRuby, they share the GVL with other threads of this ractor).
#
#     r = Ractor.new do
#       a = 1
#       Thread.new {puts "Thread in ractor: a=#{a}"}.join
#     end
#     r.join
#     # Here "Thread in ractor: a=1" will be printed
#
# == Note on code examples
#
# In the examples below, sometimes we use the following method to wait for ractors
# to make progress or finish.
#
#     def wait
#       sleep(0.1)
#     end
#
# This is **only for demonstration purposes** and shouldn't be used in a real code.
# Most of the time, #join is used to wait for ractors to finish and Ractor.receive is used
# to wait for messages.
#
# == Reference
#
# See {Ractor design doc}[rdoc-ref:ractor.md] for more details.
#
class Ractor
  #
  #  call-seq:
  #     Ractor.new(*args, name: nil) {|*args| block } -> ractor
  #
  # Creates a new \Ractor with args and a block.
  #
  # The given block (Proc) is isolated (can only read outer variables which are
  # never reassigned and refer to shareable objects). +self+
  # inside the block will refer to the current \Ractor.
  #
  #    r = Ractor.new { puts "Hi, I am #{self.inspect}" }
  #    r.join
  #    # Prints "Hi, I am #<Ractor:#2 test.rb:1 running>"
  #
  # Any +args+ passed are propagated to the block arguments by the same rules as
  # objects sent via #send/Ractor.receive. If an argument in +args+ is not shareable, it
  # will be deep copied, which might be inefficient.
  #
  #    arg = [1, 2, 3]
  #    puts "Passing: #{arg} (##{arg.object_id})"
  #    r = Ractor.new(arg) {|received_arg|
  #      puts "Received: #{received_arg} (##{received_arg.object_id})"
  #    }
  #    r.join
  #    # Prints:
  #    #   Passing: [1, 2, 3] (#280)
  #    #   Received: [1, 2, 3] (#300)
  #
  # Ractor's +name+ can be set for debugging purposes:
  #
  #    r = Ractor.new(name: 'my ractor') {}; r.join
  #    p r
  #    #=> #<Ractor:#3 my ractor test.rb:1 terminated>
  #
  def self.new(*args, name: nil, &block)
    b = block # TODO: builtin bug
    raise ArgumentError, "must be called with a block" unless block
    loc = caller_locations(1, 1).first
    loc = "#{loc.path}:#{loc.lineno}"
    __builtin_ractor_create(loc, name, args, b)
  end

  # Returns the currently executing Ractor.
  #
  #   Ractor.current #=> #<Ractor:#1 running>
  def self.current
    Primitive.attr! :leaf
    __builtin_cexpr! %q{
      rb_ractor_self(rb_ec_ractor_ptr(ec));
    }
  end

  # Returns the number of ractors currently running or blocking (waiting).
  #
  #    Ractor.count                   #=> 1
  #    r = Ractor.new(name: 'example') { Ractor.receive }
  #    Ractor.count                   #=> 2 (main + example ractor)
  #    r << 42                        # r's Ractor.receive will resume
  #    r.join                         # wait for r's termination
  #    Ractor.count                   #=> 1
  def self.count
    Primitive.attr! :leaf
    __builtin_cexpr! %q{
      ULONG2NUM(GET_VM()->ractor.cnt);
    }
  end

  #
  # call-seq:
  #    Ractor.select(*ractors_or_ports, timeout: nil) -> [ractor or port, obj] or nil
  #
  # Blocks the current Thread until one of the given ports has received a message. Returns an
  # array of two elements where the first element is the Port and the second is the received object.
  # With +timeout+ (in seconds) it returns +nil+ instead once the timeout passes.
  # This method can also accept Ractor objects themselves, and in that case will wait until one
  # has terminated and return a two-element array where the first element is the ractor and the
  # second is its termination value.
  #
  #    p1, p2 = Ractor::Port.new, Ractor::Port.new
  #    ps = [p1, p2]
  #    rs = 2.times.map do |i|
  #      Ractor.new(ps.shift, i) do |p, i|
  #        sleep rand(0.99)
  #        p.send("r#{i}")
  #        sleep rand(0.99)
  #        "r#{i} done"
  #      end
  #    end
  #
  #    waiting_on = [p1, p2, *rs]
  #    until waiting_on.empty?
  #      received_on, obj = Ractor.select(*waiting_on)
  #      waiting_on.delete(received_on)
  #      puts obj
  #    end
  #
  #    # r0
  #    # r1
  #    # r1 done
  #    # r0 done
  #
  # Closing one of the given ports raises Ractor::ClosedError, whether it was
  # closed before the call or while it waits, and even if another port has a
  # message. Nothing is lost: those messages stay queued for the next call.
  # A closed port which still has messages is receivable until it is drained.
  #
  # Ractor::ClosedError is a StopIteration, so <code>loop { Ractor.select(*ports) }</code>
  # exits silently when any of the ports is closed.
  #
  # The following example is almost equivalent to <code>ractors.map(&:value)</code> except the thread
  # is unblocked when any of the ractors has terminated as opposed to waiting for their termination in
  # the array element order.
  #
  #    values = []
  #    until ractors.empty?
  #      r, val = Ractor.select(*ractors)
  #      ractors.delete(r)
  #      values << val
  #    end
  #
  def self.select(*ports, timeout: nil)
    raise ArgumentError, 'specify at least one Ractor::Port or Ractor' if ports.empty?

    monitored = []
    others = []
    mp = nil

    begin
      ports.each do |arg|
        case arg
        when Ractor
          monitored << arg
        when Ractor::Port
          others << arg
        else
          raise ArgumentError, "should be Ractor::Port or Ractor"
        end
      end

      # One port for every watched ractor rather than one each: the exit token
      # names the ractor, so there is nothing to look the result up in.
      unless monitored.empty?
        mp = Ractor::Port.new
        monitored.each { |r| r.monitor mp }
      end

      if others.empty?
        # Nothing but ractors: one port to wait on, so no selector is built.
        token = mp.receive(timeout: timeout)
        return nil if token.nil?
      else
        result = __builtin_ractor_select_internal(mp ? [mp, *others] : others, timeout)
        return nil if result.nil?

        port, obj = result
        return [port, obj] unless port.equal?(mp)
        token = obj
      end

      r = token[0]
      [r, r.value]
    ensure
      if mp
        monitored.each { |r| r.unmonitor mp }
        mp.close
      end
    end
  end

  #
  # call-seq:
  #    Ractor.receive(timeout: nil) -> obj or nil
  #
  # Receives a message from the current ractor's default port.
  def self.receive(timeout: nil)
    Ractor.current.default_port.receive(timeout: timeout)
  end

  #
  # call-seq:
  #    Ractor.receive_all -> [objs] or nil
  #    Ractor.receive_all(timeout: timeout) -> [objs] or nil
  #    Ractor.receive_all(limit: limit) -> [objs] or nil
  #    Ractor.receive_all(timeout: timeout, limit: limit) -> [objs] or nil
  #
  # Receives messages from the current ractor's default port. If +limit+ is
  # given, at most +limit+ messages are returned; otherwise all available
  # messages are returned. If no messages are available then the call blocks
  # until at least one message arrives. With +timeout+ (in seconds) it gives
  # up waiting and returns +nil+ once it passes. Raises ArgumentError if
  # +limit+ is given and is less than or equal to 0. Returns nil if no
  # messages are available. Invoked messages are removed from the message
  # queue. If the port is closed and there are no more messages in the
  # message queue the method raises Ractor::ClosedError.
  #
  # Examples:
  #
  #    # collect all available messages
  #    msgs = Ractor.receive_all
  #
  #    # collect up to 2 messages (may return fewer if fewer are queued)
  #    msgs = Ractor.receive_all(limit: 2)
  #
  #    # collect available messages without waiting
  #    msgs = Ractor.receive_all(timeout: 0)

  def self.receive_all(timeout: nil, limit: nil)
    Ractor.current.default_port.receive_all(timeout: timeout, limit: limit)
  end

  class << self
    alias recv receive
  end

  # same as Ractor.receive
  private def receive(timeout: nil)
    default_port.receive(timeout: timeout)
  end
  alias recv receive

  # same as Ractor.receive_all
  def receive_all(timeout: nil, limit: nil)
    default_port.receive_all(timeout: timeout, limit: limit)
  end

  #
  # call-seq:
  #   ractor.send(msg, move: false) -> self
  #
  # This is equivalent to Port#send to the ractor's #default_port.
  def send(...)
    default_port.send(...)
    self
  end
  alias << send

  def inspect
    str = __builtin_cexpr! %q{ rb_sprintf("#<Ractor:#%llu", rb_ractor_id(RACTOR_PTR(self))) }
    sep = " "
    name = __builtin_cexpr! %q{ RACTOR_PTR(self)->name }
    str << sep << name if name
    loc  = __builtin_cexpr! %q{ RACTOR_PTR(self)->loc }
    str << sep << loc if loc
    terminated = __builtin_cexpr! %q{ RBOOL(RACTOR_PTR(self)->status_ == ractor_terminated) }
    str << sep << (terminated ? "terminated" : "running")  << ">"
  end

  #
  # call-seq:
  #    ractor.alive? -> true or false
  #
  # Returns +true+ if the ractor has not yet terminated, +false+ once it has
  # finished running (whether normally or by an unhandled exception).
  #
  #     r = Ractor.new { Ractor.receive }
  #     r.alive? #=> true
  #     r << :done
  #     r.join
  #     r.alive? #=> false
  #
  def alive?
    __builtin_ractor_alive_p
  end

  alias to_s inspect

  # Returns the name set in Ractor.new, or +nil+.
  def name
    Primitive.attr! :leaf
    __builtin_cexpr! %q{RACTOR_PTR(self)->name}
  end

  class RemoteError
    # The Ractor in which the uncaught exception was raised.
    attr_reader :ractor
  end

  #
  #  call-seq:
  #     ractor.close -> port
  #
  # Closes the default port. Closing a port is allowed only by the ractor which created the port.
  # Therefore, the receiver must be the current ractor.
  #
  def close
    default_port.close
  end

  #
  # call-seq:
  #    Ractor.shareable?(obj) -> true | false
  #
  # Checks if the object is shareable by ractors.
  #
  #     Ractor.shareable?(1)            #=> true -- numbers are shareable
  #     Ractor.shareable?('foo')        #=> false, unless the string is frozen due to # frozen_string_literal: true
  #     Ractor.shareable?('foo'.freeze) #=> true
  #
  # See also the "Shareable and unshareable objects" section in the \Ractor class docs.
  def self.shareable? obj
    __builtin_cexpr! %q{
      RBOOL(rb_ractor_shareable_p(obj));
    }
  end

  #
  # call-seq:
  #    Ractor.make_shareable(obj, copy: false) -> shareable_obj
  #
  # Makes +obj+ shareable between ractors.
  #
  # +obj+ and all the objects it refers to will be frozen, unless they are
  # already shareable.
  #
  # If +copy+ keyword is +true+, it will copy objects before freezing them, and will not
  # modify +obj+ or its internal objects.
  #
  # This method will raise a Ractor::Error if the object could not be made shareable.
  #
  # Note that the specification and implementation of this method are not
  # mature and may be changed in the future.
  #
  #   obj = ['test']
  #   Ractor.shareable?(obj)     #=> false
  #   Ractor.make_shareable(obj) #=> ["test"]
  #   Ractor.shareable?(obj)     #=> true
  #   obj.frozen?                #=> true
  #   obj[0].frozen?             #=> true
  #
  #   # Copy vs non-copy versions:
  #   obj1 = ['test']
  #   obj1s = Ractor.make_shareable(obj1)
  #   obj1.frozen?                        #=> true
  #   obj1s.object_id == obj1.object_id   #=> true
  #   obj2 = ['test']
  #   obj2s = Ractor.make_shareable(obj2, copy: true)
  #   obj2.frozen?                        #=> false
  #   obj2s.frozen?                       #=> true
  #   obj2s.object_id == obj2.object_id   #=> false
  #   obj2s[0].object_id == obj2[0].object_id #=> false
  #
  #   # Objects that cannot be made shareable:
  #   obj3 = Thread::Mutex.new
  #   Ractor.make_shareable(obj3) # raises a Ractor::Error
  #
  # See also the "Shareable and unshareable objects" section in the Ractor class docs.
  def self.make_shareable obj, copy: false
    if copy
      __builtin_cexpr! %q{
        rb_ractor_make_shareable_copy(obj);
      }
    else
      __builtin_cexpr! %q{
        rb_ractor_make_shareable(obj);
      }
    end
  end

  # Gets a value from ractor-local storage for the current Ractor.
  # Obsolete, use Ractor.[] instead.
  def [](sym)
    if (self != Ractor.current)
      raise RuntimeError, "Cannot get ractor local storage for non-current ractor"
    end
    Primitive.ractor_local_value(sym)
  end

  # Sets a value in ractor-local storage for the current Ractor.
  # Obsolete, use Ractor.[]= instead.
  def []=(sym, val)
    if (self != Ractor.current)
      raise RuntimeError, "Cannot set ractor local storage for non-current ractor"
    end
    Primitive.ractor_local_value_set(sym, val)
  end

  # Gets a value from ractor-local storage for the current Ractor.
  def self.[](sym)
    Primitive.ractor_local_value(sym)
  end

  # Sets a value in ractor-local storage for the current Ractor.
  def self.[]=(sym, val)
    Primitive.ractor_local_value_set(sym, val)
  end

  # call-seq:
  #   Ractor.store_if_absent(key){ init_block }
  #
  # If the corresponding ractor-local value is not set, yields a value with
  # init_block and stores the value in a thread-safe manner.
  # This method returns the stored value.
  #
  #   (1..10).map{
  #     Thread.new(it){|i|
  #       Ractor.store_if_absent(:s){ f(); i }
  #       #=> return stored value of key :s
  #     }
  #   }.map(&:value).uniq.size #=> 1 and f() is called only once
  #
  def self.store_if_absent(sym)
    Primitive.attr! :use_block
    Primitive.ractor_local_value_store_if_absent(sym)
  end

  # Returns the main ractor.
  def self.main
    Primitive.attr! :leaf
    __builtin_cexpr! %q{
      rb_ractor_self(GET_VM()->ractor.main_ractor);
    }
  end

  # Returns true if the current ractor is the main ractor.
  def self.main?
    Primitive.attr! :leaf
    __builtin_cexpr! %q{
      RBOOL(GET_VM()->ractor.main_ractor == rb_ec_ractor_ptr(ec))
    }
  end

  # internal method
  def self._require feature # :nodoc:
    if main?
      require(feature)
    else
      Primitive.ractor_require(feature)
    end
  end

  class << self
    private

    # internal method that is called when the first "Ractor.new" is called
    def _activated # :nodoc:
      return if defined?(@__ractor_require_alias_activated)
      # Put this in Object so that it comes before Rubygems require (which
      # may have code that is not ractor-safe). Gems that hijack require
      # should define their require in the Kernel module.
      Object.module_eval do
        alias_method :__ractor_original_require, :require
        def require(feature) # :nodoc:
          if Ractor.main?
            super
          else
            Ractor._require(feature)
          end
        end
        private :require
      end
      @__ractor_require_alias_activated = true
    end
  end

  #
  # call-seq:
  #   ractor.default_port -> port object
  #
  # Returns the default port of the Ractor.
  #
  def default_port
    Primitive.attr! :leaf
    __builtin_cexpr! %q{
      ractor_default_port_value(RACTOR_PTR(self))
    }
  end

  #
  # call-seq:
  #    ractor.join -> self
  #
  # Waits for the termination of the Ractor.
  # If the Ractor was aborted (terminated by an unhandled exception),
  # Ractor::RemoteError is raised in the current ractor, with the exception as its +cause+.
  #
  #     Ractor.new{}.join #=> ractor
  #
  #     Ractor.new{ raise "foo" }.join
  #     #=> raises Ractor::RemoteError, whose cause is "foo (RuntimeError)"
  #
  def join
    __builtin_ractor_join
  end

  #
  # call-seq:
  #    ractor.value -> obj
  #
  # Waits for +ractor+ to complete and returns its value. If the Ractor was aborted
  # (terminated by an unhandled exception), raises Ractor::RemoteError as #join
  # does. The termination value will be moved to the calling
  # Ractor. Therefore, at most 1 Ractor can receive another ractor's termination
  # value, and it can be received only once.
  #
  #   r = Ractor.new{ [1, 2] }
  #   r.value #=> [1, 2] (unshareable object)
  #   r.value #=> raises Ractor::Error ("The value was already taken")
  #
  #   Ractor.new(r){|r| r.value} # raises Ractor::Error in the new ractor
  #
  def value
    self.join
    __builtin_ractor_value
  end

  #
  # call-seq:
  #    ractor.monitor(port) -> true or false
  #
  # Registers the port as a monitoring port for this ractor. When the ractor
  # terminates, the port receives an Array naming the ractor and what happened to
  # it, so that several ractors can report to one port.
  #
  # * <tt>[ractor, :exited]</tt> if the ractor terminated without an unhandled
  #   exception.
  # * <tt>[ractor, :aborted]</tt> if it terminated by one.
  #
  # The Array is built for the receiving ractor, so watching many ractors does not
  # leave shareable objects behind.
  #
  # Returns +true+ if the monitor was registered (the ractor is still running).
  # Returns +false+ if the ractor had already terminated; in that case the
  # termination message is sent to the port immediately.
  #
  #     r = Ractor.new{ some_task() }
  #     r.monitor(port = Ractor::Port.new)
  #     port.receive #=> [r, :exited]
  #
  #     r = Ractor.new{ raise "foo" }
  #     r.monitor(port = Ractor::Port.new)
  #     port.receive #=> [r, :aborted]
  #
  def monitor port
    __builtin_ractor_monitor(port)
  end

  #
  # call-seq:
  #    ractor.unmonitor(port) -> self
  #
  # Unregisters the port from the monitoring ports for this ractor.
  #
  def unmonitor port
    __builtin_ractor_unmonitor(port)
  end

  #
  # call-seq:
  #   Ractor.shareable_proc(self: nil){} -> shareable proc
  #
  # Returns a shareable copy of the given block's Proc. The value of +self+
  # in the Proc will be replaced with the value passed via the `self:` keyword,
  # or +nil+ if not given.
  #
  # A shareable Proc may only read outer variables which are never reassigned
  # and refer to shareable objects.
  #
  #     a = []
  #     Ractor.shareable_proc{ p a }
  #     #=> cannot make a shareable Proc because it can refer to an unshareable instance of Array from variable 'a' (Ractor::IsolationError)
  #
  # The value of `self` in the Proc must be a shareable object.
  #
  #     Ractor.shareable_proc(self: self){}
  #     #=> self should be shareable: main (Ractor::IsolationError)
  #
  def self.shareable_proc self: (self_omitted = true; nil)
    Primitive.attr! :use_block

    Primitive.rb_builtin_shareable_proc(Primitive.arg!(:self), self_omitted)
  end

  #
  # call-seq:
  #   Ractor.shareable_lambda(self: nil){} -> shareable lambda
  #
  # Same as Ractor.shareable_proc, but returns a lambda Proc.
  #
  def self.shareable_lambda self: (self_omitted = true; nil)
    Primitive.attr! :use_block

    Primitive.rb_builtin_shareable_lambda(Primitive.arg!(:self), self_omitted)
  end

  # \Port objects transmit messages between Ractors.
  class Port
    #
    # call-seq:
    #    port.receive(timeout: nil) -> msg or nil
    #
    # Receives a message from the port (which was sent there by Port#send). Only the ractor
    # that created the port can receive messages this way.
    #
    #     port = Ractor::Port.new
    #     r = Ractor.new port do |port|
    #       port.send('message1')
    #     end
    #
    #     v1 = port.receive
    #     puts "Received: #{v1}"
    #     r.join
    #     # This will print: "Received: message1"
    #
    # The method blocks the current Thread if the message queue is empty.
    #
    #     port = Ractor::Port.new
    #     r = Ractor.new port do |port|
    #       wait
    #       puts "Still not received"
    #       port.send('message1')
    #       wait
    #       puts "Still received only one"
    #       port.send('message2')
    #     end
    #     puts "Before first receive"
    #     v1 = port.receive
    #     puts "Received: #{v1}"
    #     v2 = port.receive
    #     puts "Received: #{v2}"
    #     r.join
    #
    # Output:
    #
    #     Before first receive
    #     Still not received
    #     Received: message1
    #     Still received only one
    #     Received: message2
    #
    # With +timeout+ (in seconds) the method gives up waiting and returns +nil+
    # once it passes. A message that arrives just as the timeout expires is still
    # returned; the timeout bounds the wait, it does not cut delivery off.
    #
    #     port = Ractor::Port.new
    #     port.receive(timeout: 0.1) #=> nil
    #     port.receive(timeout: 0)   #=> nil
    #
    # A +timeout+ of 0 never blocks and reads no clock: it takes a message if one
    # is already there and returns +nil+ otherwise.
    #
    # If the port is closed and there are no more messages in the message queue,
    # the method raises Ractor::ClosedError. Closing a port while this method
    # waits on it ends the wait the same way; messages queued before the close
    # are received first.
    #
    #     port = Ractor::Port.new
    #     port.close
    #     port.receive #=> raise Ractor::ClosedError
    #
    #     port = Ractor::Port.new
    #     Thread.new { sleep 0.1; port.close }
    #     port.receive #=> raise Ractor::ClosedError, after 0.1 seconds
    #
    def receive(timeout: nil)
      __builtin.ractor_port_receive(timeout)
    end

    # call-seq:
    #    port.receive_all -> [msgs] or nil
    #    port.receive_all(timeout: timeout) -> [msgs] or nil
    #    port.receive_all(limit: limit) -> [msgs] or nil
    #    port.receive_all(timeout: timeout, limit: limit) -> [msgs] or nil
    #
    # Receives messages from the port (which were sent there by Port#send).
    # Only the ractor that created the port can receive messages this way.
    # If +limit+ is given, at most +limit+ messages are returned; otherwise
    # all available messages are returned. If the message queue is empty the
    # method blocks until at least one message arrives. With +timeout+ (in
    # seconds) the method gives up waiting and returns +nil+ once it passes;
    # the timeout bounds the wait for the first message, it does not cut
    # delivery off. Raises ArgumentError if +limit+ is given and is less
    # than or equal to 0. Returns nil if no messages are available. Invoked
    # messages are removed from the message queue.
    # If the port is closed and there are no more messages in the message queue
    # the method raises Ractor::ClosedError.
    #
    # Examples:
    #
    #    port = Ractor::Port.new
    #    r = Ractor.new(port) do |p|
    #      p.send 'm1'
    #      p.send 'm2'
    #    end
    #    port.receive_all                   #=> ['m1', 'm2']
    #    port.receive_all(limit: 1)         #=> ['m1']  # up to one message
    #    port.receive_all(limit: 0)         #=> raises ArgumentError
    #
    #    port.receive_all(timeout: 0.1)     #=> nil, if nothing is queued
    #    port.receive_all(timeout: 0)       #=> nil, without reading any clock

    def receive_all(timeout: nil, limit: nil)
      __builtin_cexpr! %q{
        ractor_port_receive_all(ec, timeout, limit, self)
      }
    end

    #
    # call-seq:
    #    port.send(msg, move: false) -> self
    #
    # Sends a message to the port to be accepted by port.receive.
    #
    #     port = Ractor::Port.new
    #     r = Ractor.new(port) do |port|
    #       port.send 'message'
    #     end
    #     value = port.receive
    #     puts "Received #{value}"
    #     # Prints: "Received message"
    #
    # The method is non-blocking (it will return immediately even if the ractor that created the port is not ready
    # to receive anything):
    #
    #     port = Ractor::Port.new
    #     r = Ractor.new(port) do |port|
    #       port.send 'test'
    #       puts "Sent successfully"
    #       # Prints: "Sent successfully" immediately
    #     end
    #
    # An attempt to send to a closed port will raise Ractor::ClosedError.
    #
    #   r = Ractor.new {Ractor::Port.new}
    #   r.join
    #   p r
    #   # "#<Ractor:#6 (irb):23 terminated>"
    #   port = r.value
    #   port.send('test') # raise Ractor::ClosedError
    #
    # If the +obj+ is unshareable, by default it will be deep copied into the receiving ractor.
    # With <tt>move: true</tt> it is moved instead, and the sending ractor can no longer use it.
    #
    # If the object is shareable, a reference to the object will be sent to the receiving ractor,
    # whatever +move+ says.
    #
    def send obj, move: false
      __builtin.ractor_port_send(obj, move)
    end

    alias << send

    #
    # call-seq:
    #    port.close
    #
    # Closes the port. Sending to a closed port is prohibited.
    # Receiving is also prohibited if there are no messages in its message queue.
    #
    # Messages already in the queue are kept: a receiver takes them before the
    # port reports itself closed. A Ractor::Port#receive waiting on the port when
    # it closes stops there and raises Ractor::ClosedError, rather than waiting
    # for a message that can no longer arrive.
    #
    # Only the Ractor which created the port is allowed to close it.
    #
    #     port = Ractor::Port.new
    #     Ractor.new port do |port|
    #       port.close #=> closing port by other ractors is not allowed (Ractor::Error)
    #     end.join
    #
    def close
      __builtin.ractor_port_close()
    end

    #
    # call-seq:
    #    port.closed? -> true/false
    #
    # Returns whether or not the port is closed.
    def closed?
      __builtin.ractor_port_closed_p()
    end

    #
    # call-seq:
    #    port.inspect -> string
    def inspect
      __builtin.cexpr! %q{
        rb_sprintf("#<Ractor::Port to:#%llu id:%zd>",
                   rb_ractor_id(RACTOR_PORT_PTR(self)->r),
                   ractor_port_id(RACTOR_PORT_PTR(self)))
      }
    end
  end
end
