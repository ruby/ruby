# frozen_string_literal: true

module Spec
  # Keeps every call in order, so that an example can check what was printed.
  # Bundler::UI::Shell and Bundler::UI::Silent both drop repeated warnings.
  class RecordingUI < Bundler::UI::Silent
    def initialize(debug: false)
      super()
      @debug = debug
      @calls = []
    end

    [:info, :confirm, :warn, :error, :debug, :trace].each do |level|
      define_method(level) do |*args, &block|
        args = [block.call] if args.empty? && block
        @calls << [level, args]
        nil
      end
    end

    def debug?
      @debug
    end

    # The arguments of each call to +level+.
    def calls(level)
      @calls.filter_map {|name, args| args if name == level }
    end

    # The first argument of each call to any of +levels+.
    def messages(*levels)
      @calls.filter_map {|name, args| args.first if levels.include?(name) }
    end
  end
end
