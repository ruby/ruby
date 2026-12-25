# frozen_string_literal: true

module Artifice
  # The base class of the fake gem servers. It implements the few parts of the
  # Sinatra DSL that they use, so that the specs don't need any web framework.
  #
  # A server inherits the routes and filters of its superclass. Its own routes
  # take precedence, and inherited filters run first. Every request is handled
  # by a new instance, so instance variables don't leak between requests.
  class Server
    class Request
      attr_reader :base_url, :host, :path_info, :env

      def initialize(base_url, host, target, headers)
        @base_url = base_url
        @host = host
        @target = target
        @path_info, @query = target.split("?", 2)
        @env = headers.to_h {|name, value| ["HTTP_#{name.upcase.tr("-", "_")}", value] }
      end

      def url
        "#{base_url}#{@target}"
      end

      def user_agent
        env["HTTP_USER_AGENT"]
      end

      def query_params
        @query.to_s.split("&").to_h do |pair|
          name, value = pair.split("=", 2)
          [name.to_sym, Server.unescape(value.to_s.tr("+", " "))]
        end
      end
    end

    Route = Struct.new(:pattern, :host, :block) do
      def match(request)
        pattern.match(request.path_info) if host.nil? || host == request.host
      end
    end

    class << self
      def call(request)
        new(request).call
      end

      # Defines a route. A `:name` segment in the path is available as
      # `params[:name]`. With `host_name`, the route only matches that host.
      def get(path, host_name: nil, &block)
        pattern = Regexp.escape(path).gsub(/:(\w+)/, '(?<\1>[^/]+)')
        own_routes << Route.new(/\A#{pattern}\z/, host_name, block)
      end

      def before(&block)
        own_filters << block
      end

      def helpers(&block)
        class_eval(&block)
      end

      def routes
        own_routes + (self == Server ? [] : superclass.routes)
      end

      def filters
        (self == Server ? [] : superclass.filters) + own_filters
      end

      def unescape(string)
        string.b.gsub(/%\h\h/) {|escaped| escaped.delete("%").hex.chr }.force_encoding(string.encoding)
      end

      private

      def own_routes
        @own_routes ||= []
      end

      def own_filters
        @own_filters ||= []
      end
    end

    attr_reader :request, :params

    def initialize(request)
      @request = request
      @params = request.query_params
      @status = 200
      @headers = {}
      @body = ""
    end

    # Returns the status, the headers and the body of the response.
    def call
      catch(:halt) do
        self.class.filters.each {|filter| instance_exec(&filter) }
        dispatch
      end

      [@status, @headers, @body]
    end

    def env
      request.env
    end

    def status(code)
      @status = code
    end

    def headers(fields)
      @headers.merge!(fields)
    end

    def content_type(type)
      headers "Content-Type" => type
    end

    def body(content)
      @body = content
    end

    def halt(code, content = "")
      status code
      body content
      throw :halt
    end

    def redirect(location)
      location = "#{request.base_url}#{location}" if location.start_with?("/")
      headers "Location" => location
      halt 302
    end

    private

    # Like in Sinatra, the value of the route's block is the response body if
    # it's a string.
    def dispatch
      route = self.class.routes.find {|candidate| candidate.match(request) }
      halt 404 unless route

      route.match(request).named_captures.each do |name, value|
        params[name.to_sym] = Server.unescape(value)
      end

      result = instance_exec(&route.block)
      body result if result.is_a?(String)
    end
  end
end
