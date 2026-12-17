# frozen_string_literal: true

##
# The global rubygems pool, available via the Compact Index API.
# Returns instances of APISpecification.

class Gem::Resolver::APISet < Gem::Resolver::Set
  autoload :GemParser, "rubygems/resolver/api_set/gem_parser"

  ##
  # The URI for the Compact Index API this APISet uses.

  attr_reader :dep_uri # :nodoc:

  ##
  # The Gem::Source that gems are fetched from

  attr_reader :source

  ##
  # The corresponding place to fetch gems.

  attr_reader :uri

  ##
  # Creates a new APISet that will retrieve gems from +uri+ using the Compact
  # Index API URL +dep_uri+ which is described at
  # https://guides.rubygems.org/rubygems-org-compact-index-api

  def initialize(dep_uri = "https://index.rubygems.org/info/", versions = {})
    super()

    dep_uri = Gem::URI dep_uri unless Gem::URI === dep_uri

    @dep_uri = dep_uri
    @uri     = dep_uri + ".."

    @client = nil
    @data   = versions
    @unavailable = []
    @source = Gem::Source.new @uri

    @to_fetch = []
  end

  ##
  # Return an array of APISpecification objects matching
  # DependencyRequest +req+.

  def find_all(req)
    res = []

    return res unless @remote

    if @to_fetch.include?(req.name)
      prefetch_now
    end

    versions(req.name).each do |ver|
      if req.dependency.match? req.name, ver[:number], @prerelease
        res << Gem::Resolver::APISpecification.new(self, ver)
      end
    end

    res
  end

  ##
  # A hint run by the resolver to allow the Set to fetch
  # data for DependencyRequests +reqs+.

  def prefetch(reqs)
    return unless @remote
    names = reqs.map {|r| r.dependency.name }
    needed = names - @data.keys - @unavailable - @to_fetch

    @to_fetch += needed
  end

  def prefetch_now # :nodoc:
    needed = @to_fetch
    @to_fetch = []

    needed.sort.each do |name|
      versions(name)
    end
  end

  def pretty_print(q) # :nodoc:
    q.group 2, "[APISet", "]" do
      q.breakable
      q.text "URI: #{@dep_uri}"

      q.breakable
      q.text "gem names:"
      q.pp @data.keys
    end
  end

  ##
  # Return data for all versions of the gem +name+.

  def versions(name) # :nodoc:
    return @data[name] if @data.key?(name)
    return [] if @unavailable.include?(name)

    infos = begin
      client.fetch_info(name)
    rescue Gem::RemoteFetcher::FetchError, Gem::CompactIndexClient::Error
      @unavailable << name
      return []
    end

    @data[name] = infos.map do |_, number, suffix, dependencies, requirements|
      suffix ||= "ruby"
      dependencies = dependencies.map {|dep_name, reqs| [dep_name, reqs.join(", ")] }
      requirements = requirements.map {|req_name, reqs| [req_name.to_sym, reqs] }.to_h

      { name: name, number: number, suffix: suffix, dependencies: dependencies, requirements: requirements }
    end
  end

  private

  def client # :nodoc:
    @client ||= @source.compact_index_client
  end
end
