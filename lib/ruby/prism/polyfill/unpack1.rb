# frozen_string_literal: true

# Polyfill for String#unpack1 with the offset parameter. Not all Ruby engines
# have Method#parameters implemented, so we check the arity instead if
# necessary.
if (unpack1 = String.instance_method(:unpack1)).respond_to?(:parameters) ? unpack1.parameters.none? { |_, name| name == :offset } : (unpack1.arity == 1)
  String.prepend(
    Module.new {
      # @implements String
      def unpack1(format, offset: 0) # :nodoc:
        if 0 == offset
          super(format)
        else
          (byteslice(offset, bytesize) or raise ArgumentError, "offset outside of string").unpack1(format)
        end
      end
    }
  )
end
