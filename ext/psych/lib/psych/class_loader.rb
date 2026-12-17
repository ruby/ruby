# frozen_string_literal: true
require_relative 'omap'
require_relative 'set'

module Psych
  class ClassLoader # :nodoc:
    BIG_DECIMAL = 'BigDecimal'
    COMPLEX     = 'Complex'
    DATA        = 'Data' unless RUBY_VERSION < "3.2"
    DATE        = 'Date'
    DATE_TIME   = 'DateTime'
    ENCODING    = 'Encoding'
    EXCEPTION   = 'Exception'
    OBJECT      = 'Object'
    PSYCH_OMAP  = 'Psych::Omap'
    PSYCH_SET   = 'Psych::Set'
    RANGE       = 'Range'
    RATIONAL    = 'Rational'
    REGEXP      = 'Regexp'
    STRUCT      = 'Struct'
    SYMBOL      = 'Symbol'

    def initialize
      @cache = CACHE.dup
    end

    def load klassname
      return nil if !klassname || klassname.empty?

      find klassname
    end

    def symbolize sym
      symbol
      sym.to_sym
    end

    # Raises if instance variables may not be restored on +obj+. The
    # unrestricted loader allows instance variables on any object.
    def check_ivars obj
    end

    # Raises if objects may not be loaded through marshal_load. The
    # unrestricted loader allows it for any class.
    def check_marshalable klassname
    end

    constants.each do |const|
      konst = const_get const
      class_eval <<~RUBY, __FILE__, __LINE__ + 1
        def #{const.to_s.downcase}
          load #{konst.inspect}
        end
      RUBY
    end

    private

    def find klassname
      @cache[klassname] ||= resolve(klassname)
    end

    def resolve klassname
      name    = klassname
      retried = false

      begin
        path2class(name)
      rescue ArgumentError, NameError => ex
        unless retried
          name    = "Struct::#{name}"
          retried = ex
          retry
        end
        raise retried
      end
    end

    CACHE = Hash[constants.map { |const|
      val = const_get const
      begin
        [val, ::Object.const_get(val)]
      rescue
        nil
      end
    }.compact].freeze

    class Restricted < ClassLoader
      # Core classes whose instances must not have instance variables
      # restored on them unless the class is explicitly permitted. Exact
      # class match only, so permitted subclasses (for example a String
      # subclass with its own ivars) still load.
      BUILTIN_CLASSES = [::String, ::Hash].freeze

      def initialize classes, symbols
        @classes = classes
        @symbols = symbols
        super()
      end

      def symbolize sym
        return super if @symbols.empty?

        if @symbols.include? sym
          super
        else
          raise DisallowedClass.new('load', 'Symbol')
        end
      end

      def check_ivars obj
        klass = obj.class
        if BUILTIN_CLASSES.include?(klass) && !@classes.include?(klass.name)
          raise DisallowedInstanceVariables.new(klass.name)
        end
      end

      def check_marshalable klassname
        raise DisallowedMarshalable.new(klassname)
      end

      private

      def find klassname
        if @classes.include? klassname
          super
        else
          raise DisallowedClass.new('load', klassname)
        end
      end
    end
  end
end
