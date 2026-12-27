# frozen_string_literal: true

require_relative "helpers/server"

class Endpoint500 < Artifice::Server
  before do
    halt 500
  end
end

require_relative "helpers/artifice"

Artifice.activate_with(Endpoint500)
