# frozen_string_literal: true

require_relative "helpers/endpoint_fallback"

class EndpointTimeout < EndpointFallback
  get "/api/v1/dependencies" do
    raise Gem::Net::ReadTimeout
  end
end

require_relative "helpers/artifice"

Artifice.activate_with(EndpointTimeout)
