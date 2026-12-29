# frozen_string_literal: true

module Spec
  # Replaces methods and constants until the example ends.
  module Stubs
    @restores = []

    class << self
      def any?
        @restores.any?
      end

      def on_restore(&block)
        @restores << block
      end

      def restore
        @restores.pop.call while any?
      end

      def replace_const(owner, name, value)
        owner.send(:remove_const, name)
        owner.const_set(name, value)
      end
    end

    # Makes a method of the object return the value or the result of the block.
    # Returns the arguments of each call, which are added as the calls are made.
    def stub!(object, name, value = nil, &block)
      block ||= proc { value }
      calls = []
      singleton = object.singleton_class
      visibility = [:public, :protected, :private].find {|v| singleton.send(:"#{v}_method_defined?", name) }
      raise NameError, "#{object.inspect} has no method `#{name}` to stub" unless visibility

      # The original method stays as it is below the prepended one.
      layer = Module.new do
        define_method(name) do |*args, **options, &blk|
          calls << (options.empty? ? args : [*args, options])
          block.call(*args, **options, &blk)
        end
        send(visibility, name)
      end

      Stubs.on_restore { layer.send(:remove_method, name) }
      singleton.prepend(layer)
      calls
    end

    # Takes the full name of an existing constant.
    def stub_const(full_name, value)
      owner_name, _, name = full_name.rpartition("::")
      owner = owner_name.empty? ? Object : Object.const_get(owner_name)
      original = owner.const_get(name, false)

      Stubs.on_restore { Stubs.replace_const(owner, name, original) }
      Stubs.replace_const(owner, name, value)
    end
  end
end
