# frozen_string_literal: true

require "bundler/mirror"

RSpec.describe Bundler::Settings::Mirror do
  let(:mirror) { Bundler::Settings::Mirror.new }

  it "returns zero when fallback_timeout is not set" do
    expect(mirror.fallback_timeout).to eq(0)
  end

  it "takes a number as a fallback_timeout" do
    mirror.fallback_timeout = 1
    expect(mirror.fallback_timeout).to eq(1)
  end

  it "takes truthy as a default fallback timeout" do
    mirror.fallback_timeout = true
    expect(mirror.fallback_timeout).to eq(0.1)
  end

  it "takes falsey as a zero fallback timeout" do
    mirror.fallback_timeout = false
    expect(mirror.fallback_timeout).to eq(0)
  end

  it "takes a string with 'true' as a default fallback timeout" do
    mirror.fallback_timeout = "true"
    expect(mirror.fallback_timeout).to eq(0.1)
  end

  it "takes a string with 'false' as a zero fallback timeout" do
    mirror.fallback_timeout = "false"
    expect(mirror.fallback_timeout).to eq(0)
  end

  it "takes a string for the uri but returns an uri object" do
    mirror.uri = "http://localhost:9292"
    expect(mirror.uri).to eq(Gem::URI("http://localhost:9292"))
  end

  it "takes an uri object for the uri" do
    mirror.uri = Gem::URI("http://localhost:9293")
    expect(mirror.uri).to eq(Gem::URI("http://localhost:9293"))
  end

  context "without a uri" do
    it "invalidates the mirror" do
      mirror.validate!
      expect(mirror.valid?).to be_falsey
    end
  end

  context "with an uri" do
    before { mirror.uri = "http://localhost:9292" }

    context "without a fallback timeout" do
      it "is not valid by default" do
        expect(mirror.valid?).to be_falsey
      end

      context "when probed" do
        let(:probe) { double }

        context "with a replying mirror" do
          before do
            allow(probe).to receive(:replies?).and_return(true)
            mirror.validate!(probe)
          end

          it "is valid" do
            expect(mirror.valid?).to be_truthy
          end
        end

        context "with a non replying mirror" do
          before do
            allow(probe).to receive(:replies?).and_return(false)
            mirror.validate!(probe)
          end

          it "is still valid" do
            expect(mirror.valid?).to be_truthy
          end
        end
      end
    end

    context "with a fallback timeout" do
      before { mirror.fallback_timeout = 1 }

      it "is not valid by default" do
        expect(mirror.valid?).to be_falsey
      end

      context "when probed" do
        let(:probe) { double }

        context "with a replying mirror" do
          before do
            allow(probe).to receive(:replies?).and_return(true)
            mirror.validate!(probe)
          end

          it "is valid" do
            expect(mirror.valid?).to be_truthy
          end

          it "is validated only once" do
            allow(probe).to receive(:replies?).and_raise("Only once!")
            mirror.validate!(probe)
            expect(mirror.valid?).to be_truthy
          end
        end

        context "with a non replying mirror" do
          before do
            allow(probe).to receive(:replies?).and_return(false)
            mirror.validate!(probe)
          end

          it "is not valid" do
            expect(mirror.valid?).to be_falsey
          end

          it "is validated only once" do
            allow(probe).to receive(:replies?).and_raise("Only once!")
            mirror.validate!(probe)
            expect(mirror.valid?).to be_falsey
          end
        end
      end
    end

    describe "#==" do
      it "returns true if uri and fallback timeout are the same" do
        uri = "https://ruby.taobao.org"
        mirror = Bundler::Settings::Mirror.new(uri, 1)
        another_mirror = Bundler::Settings::Mirror.new(uri, 1)

        expect(mirror == another_mirror).to be true
      end
    end
  end
end

RSpec.describe Bundler::Settings::Mirrors do
  let(:localhost_uri) { Gem::URI("http://localhost:9292") }

  context "with a just created mirror" do
    let(:mirrors) do
      probe = double
      allow(probe).to receive(:replies?).and_return(true)
      Bundler::Settings::Mirrors.new(probe)
    end

    it "returns a mirror that contains the source uri for an unknown uri" do
      mirror = mirrors.for("http://rubygems.org/")
      expect(mirror).to eq(Bundler::Settings::Mirror.new("http://rubygems.org/"))
    end

    it "parses a mirror key and returns a mirror for the parsed uri" do
      mirrors.parse("mirror.http://rubygems.org/", localhost_uri)
      expect(mirrors.for("http://rubygems.org/").uri).to eq(localhost_uri)
    end

    it "parses a relative mirror key and returns a mirror for the parsed http uri" do
      mirrors.parse("mirror.rubygems.org", localhost_uri)
      expect(mirrors.for("http://rubygems.org/").uri).to eq(localhost_uri)
    end

    it "parses a relative mirror key and returns a mirror for the parsed https uri" do
      mirrors.parse("mirror.rubygems.org", localhost_uri)
      expect(mirrors.for("https://rubygems.org/").uri).to eq(localhost_uri)
    end

    context "with a value that is not a usable URL" do
      def message_for(name)
        "The value of the `mirror.#{name}` setting is not a valid URL. It must look like `https://host/`, and " \
          "reserved characters such as `/` in a user name or password must be percent-encoded. " \
          "Run `bundle config list` to see where it is set."
      end

      ["https://user:pa/ss@localhost:9292", "https://user:pa ss@localhost:9292", "//user:pass@localhost:9292"].each do |value|
        it "rejects #{value} without printing it" do
          expect { mirrors.parse("mirror.all", value) }.to raise_error(Bundler::InvalidOption) do |error|
            expect(error.message).to eq(message_for("all"))
            expect(error.cause).to be_nil
          end
        end
      end

      ["localhost:9292", "user:pass@localhost:9292", "https:/user:pass@localhost:9292", "https:///user:pass@localhost:9292"].each do |value|
        it "rejects #{value} without printing it when the mirror is used" do
          mirrors.parse("mirror.all", value)
          expect { mirrors.for("http://rubygems.org/") }.to raise_error(Bundler::InvalidOption, message_for("all"))
        end

        it "ignores #{value} when the mirror is for another source" do
          mirrors.parse("mirror.http://example.org/", value)
          expect(mirrors.for("http://rubygems.org/").uri).to eq(Gem::URI("http://rubygems.org/"))
          expect { mirrors.for("http://example.org/") }.to raise_error(Bundler::InvalidOption, message_for("http://example.org/"))
        end
      end

      it "leaves the credentials in the name of the setting out of the error" do
        {
          "http://user:pass@rubygems.org/" => "http://rubygems.org/",
          "http://user:12/ss@rubygems.org/" => "http://rubygems.org/",
          "s3://id:secret@bucket/" => "s3://bucket/",
          "user:pass@rubygems.org" => "rubygems.org",
        }.each do |name, printed|
          expect { mirrors.parse("mirror.#{name}", "localhost") }.to raise_error(Bundler::InvalidOption, %r{`mirror\.#{Regexp.escape(printed)}/?` setting})
        end
      end

      it "accepts a file URL" do
        mirrors.parse("mirror.all", "file:/foo")
        expect(mirrors.for("http://rubygems.org/").uri).to eq(Gem::URI("file:/foo/"))
      end
    end

    context "with a uri parsed already" do
      before { mirrors.parse("mirror.http://rubygems.org/", localhost_uri) }

      it "takes a mirror fallback_timeout and assigns the timeout" do
        mirrors.parse("mirror.http://rubygems.org.fallback_timeout", "2")
        expect(mirrors.for("http://rubygems.org/").fallback_timeout).to eq(2)
      end

      it "parses a 'true' fallback timeout and sets the default timeout" do
        mirrors.parse("mirror.http://rubygems.org.fallback_timeout", "true")
        expect(mirrors.for("http://rubygems.org/").fallback_timeout).to eq(0.1)
      end

      it "parses a 'false' fallback timeout and sets it to zero" do
        mirrors.parse("mirror.http://rubygems.org.fallback_timeout", "false")
        expect(mirrors.for("http://rubygems.org/").fallback_timeout).to eq(0)
      end
    end
  end

  context "with a mirror prober that replies on time" do
    let(:mirrors) do
      probe = double
      allow(probe).to receive(:replies?).and_return(true)
      Bundler::Settings::Mirrors.new(probe)
    end

    context "with a default fallback_timeout for rubygems.org" do
      before do
        mirrors.parse("mirror.http://rubygems.org/", localhost_uri)
        mirrors.parse("mirror.http://rubygems.org.fallback_timeout", "true")
      end

      it "returns localhost" do
        expect(mirrors.for("http://rubygems.org").uri).to eq(localhost_uri)
      end
    end

    context "with a mirror for all" do
      before do
        mirrors.parse("mirror.all", localhost_uri)
      end

      context "without a fallback timeout" do
        it "returns localhost uri for rubygems" do
          expect(mirrors.for("http://rubygems.org").uri).to eq(localhost_uri)
        end

        it "returns localhost for any other url" do
          expect(mirrors.for("http://whatever.com/").uri).to eq(localhost_uri)
        end
      end
      context "with a fallback timeout" do
        before { mirrors.parse("mirror.all.fallback_timeout", "1") }

        it "returns localhost uri for rubygems" do
          expect(mirrors.for("http://rubygems.org").uri).to eq(localhost_uri)
        end

        it "returns localhost for any other url" do
          expect(mirrors.for("http://whatever.com/").uri).to eq(localhost_uri)
        end
      end
    end
  end

  context "with a mirror prober that does not reply on time" do
    let(:mirrors) do
      probe = double
      allow(probe).to receive(:replies?).and_return(false)
      Bundler::Settings::Mirrors.new(probe)
    end

    context "with a localhost mirror for all" do
      before { mirrors.parse("mirror.all", localhost_uri) }

      context "without a fallback timeout" do
        it "returns localhost" do
          expect(mirrors.for("http://whatever.com").uri).to eq(localhost_uri)
        end
      end

      context "with a fallback timeout" do
        before { mirrors.parse("mirror.all.fallback_timeout", "true") }

        it "returns the source uri, not localhost" do
          expect(mirrors.for("http://whatever.com").uri).to eq(Gem::URI("http://whatever.com/"))
        end
      end
    end

    context "with localhost as a mirror for rubygems.org" do
      before { mirrors.parse("mirror.http://rubygems.org/", localhost_uri) }

      context "without a fallback timeout" do
        it "returns the uri that is not mirrored" do
          expect(mirrors.for("http://whatever.com").uri).to eq(Gem::URI("http://whatever.com/"))
        end

        it "returns localhost for rubygems.org" do
          expect(mirrors.for("http://rubygems.org/").uri).to eq(localhost_uri)
        end
      end

      context "with a fallback timeout" do
        before { mirrors.parse("mirror.http://rubygems.org/.fallback_timeout", "true") }

        it "returns the uri that is not mirrored" do
          expect(mirrors.for("http://whatever.com").uri).to eq(Gem::URI("http://whatever.com/"))
        end

        it "returns rubygems.org for rubygems.org when the mirror has no host" do
          mirrors.parse("mirror.http://rubygems.org/", "localhost:9292")
          expect(mirrors.for("http://rubygems.org/").uri).to eq(Gem::URI("http://rubygems.org/"))
        end

        it "returns rubygems.org for rubygems.org" do
          expect(mirrors.for("http://rubygems.org/").uri).to eq(Gem::URI("http://rubygems.org/"))
        end
      end
    end
  end
end

RSpec.describe Bundler::Settings::TCPSocketProbe do
  let(:probe) { Bundler::Settings::TCPSocketProbe.new }

  context "with a listening TCP Server" do
    def with_server_and_mirror
      server = TCPServer.new("127.0.0.1", 0)
      mirror = Bundler::Settings::Mirror.new("http://127.0.0.1:#{server.addr[1]}", 1)
      yield server, mirror
      server.close unless server.closed?
    end

    it "probes the server correctly" do
      with_server_and_mirror do |server, mirror|
        expect(server.closed?).to be_falsey
        expect(probe.replies?(mirror)).to be_truthy
      end
    end

    it "probes falsey when the server is down" do
      with_server_and_mirror do |server, mirror|
        server.close
        expect(probe.replies?(mirror)).to be_falsey
      end
    end
  end

  context "with an invalid mirror" do
    let(:mirror) { Bundler::Settings::Mirror.new("http://127.0.0.127:9292", true) }

    it "fails with a timeout when there is nothing to tcp handshake" do
      expect(probe.replies?(mirror)).to be_falsey
    end
  end

  context "when connect fails immediately" do
    let(:mirror) { Bundler::Settings::Mirror.new("http://127.0.0.1:9292", 1) }

    it "probes falsey instead of raising" do
      allow_any_instance_of(Socket).to receive(:connect_nonblock).and_raise(Errno::EHOSTUNREACH)
      expect(probe.replies?(mirror)).to be_falsey
    end
  end

  context "when the mirror host does not resolve" do
    let(:mirror) { Bundler::Settings::Mirror.new("http://mirror.example:9292", 1) }

    it "probes falsey instead of raising" do
      allow(Socket).to receive(:getaddrinfo).and_raise(SocketError, "getaddrinfo: nodename nor servname provided, or not known")
      expect(probe.replies?(mirror)).to be_falsey
    end
  end
end

RSpec.describe Bundler::MirrorSockets do
  def probed_addresses(uri)
    addresses = []
    Bundler::MirrorSockets.new(Bundler::Settings::Mirror.new(uri, 1)).any? do |_socket, address, _timeout|
      addresses << Addrinfo.new(address).ip_address
      false
    end
    addresses
  end

  it "closes the socket when the block raises" do
    yielded = nil
    expect do
      Bundler::MirrorSockets.new(Bundler::Settings::Mirror.new("http://127.0.0.1:9292", 1)).any? do |socket, _address, _timeout|
        yielded = socket
        raise "boom"
      end
    end.to raise_error(RuntimeError, "boom")
    expect(yielded).to be_closed
  end

  it "opens one socket per address" do
    expect(probed_addresses("http://127.0.0.1:9292")).to eq(["127.0.0.1"])
  end

  it "resolves an IPv6 literal host" do
    begin
      Socket.new(:INET6, :STREAM).close
    rescue Errno::EAFNOSUPPORT
      skip "IPv6 is not supported by this kernel"
    end

    expect(probed_addresses("http://[::1]:9292")).to eq(["::1"])
  end
end
