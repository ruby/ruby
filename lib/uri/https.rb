# frozen_string_literal: false
# = uri/https.rb
#
# Author:: Akira Yamada <akira@ruby-lang.org>
# License:: You can redistribute it and/or modify it under the same term as Ruby.
#
# See URI for general documentation
#

require_relative 'http'

module URI

  # :markup: markdown
  #
  # \Class \URI::HTTPS is a subclass of class URI::HTTP.
  #
  # Its only differences:
  #
  # - It overrides constant DEFAULT_PORT with a new value `443` (replacing `80`).
  # - It registers scheme with a new value `HTTPS` (replacing `HTTP`).
  class HTTPS < HTTP
    # A Default port of 443 for URI::HTTPS
    DEFAULT_PORT = 443
  end

  register_scheme 'HTTPS', HTTPS
end
