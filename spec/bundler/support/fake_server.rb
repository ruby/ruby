# frozen_string_literal: true

module Spec
  # Answers HTTP requests made by the test process, so that an example can use the
  # real fetchers. A command that needs a gem server uses the `artifice` option.
  module FakeServer
    # Serves +responses+ until the end of the example, and returns the list that
    # every Artifice::Server::Request is added to.
    #
    # The keys are paths, and any other path is a 404. A response is the body, a
    # status, an error to raise, or a proc that takes the request and returns one
    # of these. An array has one response for each request.
    def fake_server(responses)
      # Gem::Request::ConnectionPools keeps the client from when it's loaded.
      require "rubygems/request"
      require_relative "artifice/helpers/artifice"

      requests = []
      @original_http_client ||= Gem::Request::ConnectionPools.client

      endpoint = lambda do |request|
        requests << request

        response = responses.fetch(request.path_info, 404)
        response = response.shift if response.is_a?(Array)
        response = response.call(request) if response.is_a?(Proc)

        case response
        when Integer then [response, {}, ""]
        when String then [200, {}, response]
        else raise response
        end
      end

      Artifice.activate_with(endpoint)
      Gem::Request::ConnectionPools.client = Gem::Net::HTTP

      requests
    end

    def stop_fake_server
      return unless @original_http_client

      Artifice.deactivate
      Gem::Request::ConnectionPools.client = @original_http_client
      @original_http_client = nil
    end
  end
end
