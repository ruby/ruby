# frozen_string_literal: true

require "stringio"
require_relative "server"
require_relative "../../vendored_net_http"

module Artifice
  module Net
    class HTTP < ::Gem::Net::HTTP
      STATUS_MESSAGES = {
        200 => "OK",
        206 => "Partial Content",
        302 => "Found",
        304 => "Not Modified",
        401 => "Unauthorized",
        403 => "Forbidden",
        404 => "Not Found",
        413 => "Content Too Large",
        429 => "Too Many Requests",
        500 => "Internal Server Error",
      }.freeze

      class << self
        attr_accessor :endpoint
      end

      # Gem::Net::HTTP uses a @newimpl instance variable to decide whether
      # to use a legacy implementation. Since we are subclassing
      # Gem::Net::HTTP, we must set it
      @newimpl = true

      # We don't need to connect, so blank out this method
      def connect
      end

      # Replace the Gem::Net::HTTP request method with a method
      # that dispatches the request to the endpoint.
      #
      # @param [Net::HTTPRequest] req A Gem::Net::HTTPRequest
      #   object, or one if its subclasses
      # @return [Net::HTTPResponse]
      #
      # @yield [Net::HTTPResponse] If a block is provided,
      #   this method will yield the Gem::Net::HTTPResponse to
      #   it after the body is read.
      def request(req, body = nil, &block)
        raise NotImplementedError, "The fake servers only support GET, got #{req.method} #{req.path}" unless req.method == "GET"

        scheme = use_ssl? ? "https" : "http"
        request = Server::Request.new("#{scheme}://#{addr_port}", address, req.path, req.each_header)

        make_net_http_response(*self.class.endpoint.call(request), &block)
      end

      private

      # This method takes a response from the endpoint and creates a
      # Gem::Net::HTTPResponse. Instead of trying to mock HTTPResponse
      # directly, we just convert it into a String that looks like a normal
      # HTTP response and call Gem::Net::HTTPResponse.read_new
      #
      # @param [Integer] status
      # @param [Hash] headers
      # @param [String] body
      # @return [Net::HTTPResponse]
      # @yield [Net::HTTPResponse] If a block is provided, yield the
      #   response to it after the body is read
      def make_net_http_response(status, headers, body)
        response_string = []
        response_string << "HTTP/1.1 #{status} #{STATUS_MESSAGES.fetch(status)}"

        headers.each do |header, value|
          response_string << "#{header}: #{value}"
        end
        response_string << "Content-Length: #{body.bytesize}" unless status == 304

        response_string << "" << body

        response_io = ::Gem::Net::BufferedIO.new(StringIO.new(response_string.join("\n")))
        res = ::Gem::Net::HTTPResponse.read_new(response_io)

        res.reading_body(response_io, true) do
          yield res if block_given?
        end

        res
      end
    end
  end
end
