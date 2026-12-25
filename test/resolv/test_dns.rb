# frozen_string_literal: false
require 'test/unit'
require 'resolv'
require 'socket'
require 'tempfile'

class TestResolvDNS < Test::Unit::TestCase
  def setup
    @save_do_not_reverse_lookup = BasicSocket.do_not_reverse_lookup
    BasicSocket.do_not_reverse_lookup = true
  end

  def teardown
    BasicSocket.do_not_reverse_lookup = @save_do_not_reverse_lookup
  end

  def with_tcp(host, port)
    t = TCPServer.new(host, port)
    begin
      t.listen(1)
      yield t
    ensure
      t.close
    end
  end

  def with_udp(host, port)
    u = UDPSocket.new
    begin
      u.bind(host, port)
      yield u
    ensure
      u.close
    end
  end

  def with_udp_and_tcp(host, port)
    if port == 0
      # Automatic port; we might need to retry until we find a port which is free on both UDP _and_ TCP.
      retries_remaining = 10
      ts = []
      us = []
      begin
        begin
          us << UDPSocket.new
          us.last.bind(host, 0)
          _, udp_port, _, _ = us.last.addr
          ts << TCPServer.new(host, udp_port)
          ts.last.listen(1)
        rescue Errno::EADDRINUSE, Errno::EACCES
          # ADDRINUSE is what should get thrown if we try and bind a port which is already bound on UNIXen,
          # but windows can sometimes throw EACCESS.
          # See: https://stackoverflow.com/questions/48478869/cannot-bind-to-some-ports-due-to-permission-denied
          retries_remaining -= 1
          retry if retries_remaining > 0
          # Windows and MinGW CI can't bind to the same port with ten retries.
          omit if /mswin|mingw/ =~ RUBY_PLATFORM
          raise
        end

        # If we get to this point, we have a valid t & u socket
        yield us.last, ts.last
      ensure
        ts.each(&:close)
        us.each(&:close)
      end
    else
      # Explicitly specified port, don't retry the bind.
      with_udp(host, port) do |u|
        with_tcp(host, port) do |t|
          yield u, t
        end
      end
    end
  end

  def test_conf_ndots
    # ndots defaults to 1
    conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1', search: ['local'])
    conf.lazy_initialize
    candidates = conf.generate_candidates('example.com')
    assert_equal 2, candidates.size
    assert_equal 'example.com', candidates[0].to_s
    assert_equal 'example.com.local', candidates[1].to_s

    # ndots is 2: search path is used first
    conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1', search: ['local'], ndots: 2)
    conf.lazy_initialize
    candidates = conf.generate_candidates('example.com')
    assert_equal 2, candidates.size
    assert_equal 'example.com.local', candidates[0].to_s
    assert_equal 'example.com', candidates[1].to_s
  end

  def test_conf_search
    conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1')
    conf.lazy_initialize
    candidates = conf.generate_candidates('example.com')
    assert_equal candidates.size, candidates.uniq.size
    assert_equal 'example.com', candidates[0].to_s

    conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1', search: ['local'])
    conf.lazy_initialize
    candidates = conf.generate_candidates('example.com')
    assert_equal 2, candidates.size
    assert_equal 'example.com', candidates[0].to_s
    assert_equal 'example.com.local', candidates[1].to_s
  end

  def test_conf_search_root_domain
    # Label.split turns both '.' and '' into the root label list
    ['.', ''].each do |domain|
      [0, 1, 2].each do |ndots|
        conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1', search: [domain], ndots: ndots)
        conf.lazy_initialize
        candidates = conf.generate_candidates('example.com')
        assert_equal ['example.com'], candidates.map(&:to_s)
      end
    end

    conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1', search: ['.', 'local'])
    conf.lazy_initialize
    candidates = conf.generate_candidates('example.com')
    assert_equal ['example.com', 'example.com.local'], candidates.map(&:to_s)
  end

  def test_conf_search_skips_candidate_over_255_octets
    # 246 octets encoded, so a search domain may add at most 9 more.
    name = (["a" * 63] * 3 + ["a" * 52]).join(".")
    conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1', search: ['b' * 9, 'c' * 8], ndots: 1)
    conf.lazy_initialize
    candidates = conf.generate_candidates(name)
    assert_equal [name, "#{name}.#{'c' * 8}"], candidates.map(&:to_s)
    msg = Resolv::DNS::Message.new
    msg.add_question(candidates[1], Resolv::DNS::Resource::IN::A)
    assert_equal candidates[1], Resolv::DNS::Message.decode(msg.encode).question[0][0]

    conf = Resolv::DNS::Config.new(nameserver: '127.0.0.1', search: ['b' * 9], ndots: 5)
    conf.lazy_initialize
    candidates = conf.generate_candidates(name)
    assert_equal [name], candidates.map(&:to_s)
  end

  def test_query_ipv4_address
    begin
      OpenSSL
    rescue LoadError
      omit 'autoload problem. see [ruby-dev:45021][Bug #5786]'
    end if defined?(OpenSSL)

    with_udp('127.0.0.1', 0) {|u|
      _, server_port, _, server_address = u.addr
      begin
        client_thread = Thread.new {
          Resolv::DNS.open(:nameserver_port => [[server_address, server_port]]) {|dns|
            dns.getresources("foo.example.org", Resolv::DNS::Resource::IN::A)
          }
        }
        server_thread = Thread.new {
          msg, (_, client_port, _, client_address) = Timeout.timeout(5) {u.recvfrom(4096)}
          id, word2, qdcount, ancount, nscount, arcount = msg.unpack("nnnnnn")
          qr =     (word2 & 0x8000) >> 15
          opcode = (word2 & 0x7800) >> 11
          aa =     (word2 & 0x0400) >> 10
          tc =     (word2 & 0x0200) >> 9
          rd =     (word2 & 0x0100) >> 8
          ra =     (word2 & 0x0080) >> 7
          z =      (word2 & 0x0070) >> 4
          rcode =   word2 & 0x000f
          rest = msg[12..-1]
          assert_equal(0, qr) # 0:query 1:response
          assert_equal(0, opcode) # 0:QUERY 1:IQUERY 2:STATUS
          assert_equal(0, aa) # Authoritative Answer
          assert_equal(0, tc) # TrunCation
          assert_equal(1, rd) # Recursion Desired
          assert_equal(0, ra) # Recursion Available
          assert_equal(0, z) # Reserved for future use
          assert_equal(0, rcode) # 0:No-error 1:Format-error 2:Server-failure 3:Name-Error 4:Not-Implemented 5:Refused
          assert_equal(1, qdcount) # number of entries in the question section.
          assert_equal(0, ancount) # number of entries in the answer section.
          assert_equal(0, nscount) # number of entries in the authority records section.
          assert_equal(0, arcount) # number of entries in the additional records section.
          name = [3, "foo", 7, "example", 3, "org", 0].pack("Ca*Ca*Ca*C")
          assert_operator(rest, :start_with?, name)
          rest = rest[name.length..-1]
          assert_equal(4, rest.length)
          qtype, _ = rest.unpack("nn")
          assert_equal(1, qtype) # A
          assert_equal(1, qtype) # IN
          id = id
          qr = 1
          opcode = opcode
          aa = 0
          tc = 0
          rd = rd
          ra = 1
          z = 0
          rcode = 0
          qdcount = 0
          ancount = 1
          nscount = 0
          arcount = 0
          word2 = (qr << 15) |
                  (opcode << 11) |
                  (aa << 10) |
                  (tc << 9) |
                  (rd << 8) |
                  (ra << 7) |
                  (z << 4) |
                  rcode
          msg = [id, word2, qdcount, ancount, nscount, arcount].pack("nnnnnn")
          type = 1
          klass = 1
          ttl = 3600
          rdlength = 4
          rdata = [192,0,2,1].pack("CCCC") # 192.0.2.1 (TEST-NET address) RFC 3330
          rr = [name, type, klass, ttl, rdlength, rdata].pack("a*nnNna*")
          msg << rr
          u.send(msg, 0, client_address, client_port)
        }
        result, _ = assert_join_threads([client_thread, server_thread])
        assert_instance_of(Array, result)
        assert_equal(1, result.length)
        rr = result[0]
        assert_instance_of(Resolv::DNS::Resource::IN::A, rr)
        assert_instance_of(Resolv::IPv4, rr.address)
        assert_equal("192.0.2.1", rr.address.to_s)
        assert_equal(3600, rr.ttl)
      end
    }
  end

  def test_query_ipv4_address_truncated_tcp_fallback
    begin
      OpenSSL
    rescue LoadError
      skip 'autoload problem. see [ruby-dev:45021][Bug #5786]'
    end if defined?(OpenSSL)

    num_records = 50

    with_udp_and_tcp('127.0.0.1', 0) {|u, t|
      _, server_port, _, server_address = u.addr
      client_thread = Thread.new {
        Resolv::DNS.open(:nameserver_port => [[server_address, server_port]]) {|dns|
          dns.getresources("foo.example.org", Resolv::DNS::Resource::IN::A)
        }
      }
      udp_server_thread = Thread.new {
        msg, (_, client_port, _, client_address) = Timeout.timeout(5) {u.recvfrom(4096)}
        id, word2, qdcount, ancount, nscount, arcount = msg.unpack("nnnnnn")
        qr =     (word2 & 0x8000) >> 15
        opcode = (word2 & 0x7800) >> 11
        aa =     (word2 & 0x0400) >> 10
        tc =     (word2 & 0x0200) >> 9
        rd =     (word2 & 0x0100) >> 8
        ra =     (word2 & 0x0080) >> 7
        z =      (word2 & 0x0070) >> 4
        rcode =   word2 & 0x000f
        rest = msg[12..-1]
        assert_equal(0, qr) # 0:query 1:response
        assert_equal(0, opcode) # 0:QUERY 1:IQUERY 2:STATUS
        assert_equal(0, aa) # Authoritative Answer
        assert_equal(0, tc) # TrunCation
        assert_equal(1, rd) # Recursion Desired
        assert_equal(0, ra) # Recursion Available
        assert_equal(0, z) # Reserved for future use
        assert_equal(0, rcode) # 0:No-error 1:Format-error 2:Server-failure 3:Name-Error 4:Not-Implemented 5:Refused
        assert_equal(1, qdcount) # number of entries in the question section.
        assert_equal(0, ancount) # number of entries in the answer section.
        assert_equal(0, nscount) # number of entries in the authority records section.
        assert_equal(0, arcount) # number of entries in the additional records section.
        name = [3, "foo", 7, "example", 3, "org", 0].pack("Ca*Ca*Ca*C")
        assert_operator(rest, :start_with?, name)
        rest = rest[name.length..-1]
        assert_equal(4, rest.length)
        qtype, _ = rest.unpack("nn")
        assert_equal(1, qtype) # A
        assert_equal(1, qtype) # IN
        id = id
        qr = 1
        opcode = opcode
        aa = 0
        tc = 1
        rd = rd
        ra = 1
        z = 0
        rcode = 0
        qdcount = 0
        ancount = num_records
        nscount = 0
        arcount = 0
        word2 = (qr << 15) |
                (opcode << 11) |
                (aa << 10) |
                (tc << 9) |
                (rd << 8) |
                (ra << 7) |
                (z << 4) |
                rcode
        msg = [id, word2, qdcount, ancount, nscount, arcount].pack("nnnnnn")
        type = 1
        klass = 1
        ttl = 3600
        rdlength = 4
        num_records.times do |i|
          rdata = [192,0,2,i].pack("CCCC") # 192.0.2.x (TEST-NET address) RFC 3330
          rr = [name, type, klass, ttl, rdlength, rdata].pack("a*nnNna*")
          msg << rr
        end
        u.send(msg[0...512], 0, client_address, client_port)
      }
      tcp_server_thread = Thread.new {
        ct = t.accept
        msg = ct.recv(512)
        msg.slice!(0..1) # Size (only for TCP)
        id, word2, qdcount, ancount, nscount, arcount = msg.unpack("nnnnnn")
        qr =     (word2 & 0x8000) >> 15
        opcode = (word2 & 0x7800) >> 11
        aa =     (word2 & 0x0400) >> 10
        tc =     (word2 & 0x0200) >> 9
        rd =     (word2 & 0x0100) >> 8
        ra =     (word2 & 0x0080) >> 7
        z =      (word2 & 0x0070) >> 4
        rcode =   word2 & 0x000f
        rest = msg[12..-1]
        assert_equal(0, qr) # 0:query 1:response
        assert_equal(0, opcode) # 0:QUERY 1:IQUERY 2:STATUS
        assert_equal(0, aa) # Authoritative Answer
        assert_equal(0, tc) # TrunCation
        assert_equal(1, rd) # Recursion Desired
        assert_equal(0, ra) # Recursion Available
        assert_equal(0, z) # Reserved for future use
        assert_equal(0, rcode) # 0:No-error 1:Format-error 2:Server-failure 3:Name-Error 4:Not-Implemented 5:Refused
        assert_equal(1, qdcount) # number of entries in the question section.
        assert_equal(0, ancount) # number of entries in the answer section.
        assert_equal(0, nscount) # number of entries in the authority records section.
        assert_equal(0, arcount) # number of entries in the additional records section.
        name = [3, "foo", 7, "example", 3, "org", 0].pack("Ca*Ca*Ca*C")
        assert_operator(rest, :start_with?, name)
        rest = rest[name.length..-1]
        assert_equal(4, rest.length)
        qtype, _ = rest.unpack("nn")
        assert_equal(1, qtype) # A
        assert_equal(1, qtype) # IN
        id = id
        qr = 1
        opcode = opcode
        aa = 0
        tc = 0
        rd = rd
        ra = 1
        z = 0
        rcode = 0
        qdcount = 0
        ancount = num_records
        nscount = 0
        arcount = 0
        word2 = (qr << 15) |
                (opcode << 11) |
                (aa << 10) |
                (tc << 9) |
                (rd << 8) |
                (ra << 7) |
                (z << 4) |
                rcode
        msg = [id, word2, qdcount, ancount, nscount, arcount].pack("nnnnnn")
        type = 1
        klass = 1
        ttl = 3600
        rdlength = 4
        num_records.times do |i|
          rdata = [192,0,2,i].pack("CCCC") # 192.0.2.x (TEST-NET address) RFC 3330
          rr = [name, type, klass, ttl, rdlength, rdata].pack("a*nnNna*")
          msg << rr
        end
        msg = "#{[msg.bytesize].pack("n")}#{msg}" # Prefix with size
        ct.send(msg, 0)
        ct.close
      }
      result, _ = assert_join_threads([client_thread, udp_server_thread, tcp_server_thread])
      assert_instance_of(Array, result)
      assert_equal(50, result.length)
      result.each_with_index do |rr, i|
        assert_instance_of(Resolv::DNS::Resource::IN::A, rr)
        assert_instance_of(Resolv::IPv4, rr.address)
        assert_equal("192.0.2.#{i}", rr.address.to_s)
        assert_equal(3600, rr.ttl)
      end
    }
  end

  def test_query_ipv4_duplicate_responses
    begin
      OpenSSL
    rescue LoadError
      omit 'autoload problem. see [ruby-dev:45021][Bug #5786]'
    end if defined?(OpenSSL)

    with_udp('127.0.0.1', 0) {|u|
      _, server_port, _, server_address = u.addr
      begin
        client_thread = Thread.new {
          Resolv::DNS.open(:nameserver_port => [[server_address, server_port]], :search => ['bad1.com', 'bad2.com', 'good.com'], ndots: 5, use_ipv6: false) {|dns|
            dns.getaddress("example")
          }
        }
        server_thread = Thread.new {
          3.times do
            msg, (_, client_port, _, client_address) = Timeout.timeout(5) {u.recvfrom(4096)}
            id, flags, qdcount, ancount, nscount, arcount = msg.unpack("nnnnnn")

            qr =     (flags & 0x8000) >> 15
            opcode = (flags & 0x7800) >> 11
            aa =     (flags & 0x0400) >> 10
            tc =     (flags & 0x0200) >> 9
            rd =     (flags & 0x0100) >> 8
            ra =     (flags & 0x0080) >> 7
            z =      (flags & 0x0070) >> 4
            rcode =   flags & 0x000f
            _rest = msg[12..-1]

            questions = msg.bytes[12..-1]
            labels = []
            idx = 0
            while idx < questions.length-5
              size = questions[idx]
              labels << questions[idx+1..idx+size].pack('c*')
              idx += size+1
            end
            hostname = labels.join('.')

            if hostname == "example.good.com"
              id = id
              qr = 1
              opcode = opcode
              aa = 0
              tc = 0
              rd = rd
              ra = 1
              z = 0
              rcode = 0
              qdcount = 1
              ancount = 1
              nscount = 0
              arcount = 0
              word2 = (qr << 15) |
                      (opcode << 11) |
                      (aa << 10) |
                      (tc << 9) |
                      (rd << 8) |
                      (ra << 7) |
                      (z << 4) |
                      rcode
              msg = [id, word2, qdcount, ancount, nscount, arcount].pack("nnnnnn")
              msg << questions.pack('c*')
              type = 1
              klass = 1
              ttl = 3600
              rdlength = 4
              rdata = [52,0,2,1].pack("CCCC")
              rr = [0xc00c, type, klass, ttl, rdlength, rdata].pack("nnnNna*")
              msg << rr
              rdata = [52,0,2,2].pack("CCCC")
              rr = [0xc00c, type, klass, ttl, rdlength, rdata].pack("nnnNna*")
              msg << rr

              u.send(msg, 0, client_address, client_port)
            else
              id = id
              qr = 1
              opcode = opcode
              aa = 0
              tc = 0
              rd = rd
              ra = 1
              z = 0
              rcode = 3
              qdcount = 1
              ancount = 0
              nscount = 0
              arcount = 0
              word2 = (qr << 15) |
                      (opcode << 11) |
                      (aa << 10) |
                      (tc << 9) |
                      (rd << 8) |
                      (ra << 7) |
                      (z << 4) |
                      rcode
              msg = [id, word2, qdcount, ancount, nscount, arcount].pack("nnnnnn")
              msg << questions.pack('c*')

              u.send(msg, 0, client_address, client_port)
              u.send(msg, 0, client_address, client_port)
            end
          end
        }
        result, _ = assert_join_threads([client_thread, server_thread])
        assert_instance_of(Resolv::IPv4, result)
        assert_equal("52.0.2.1", result.to_s)
      end
    }
  end

  def test_query_ipv4_address_timeout
    with_udp('127.0.0.1', 0) {|u|
      _, port , _, host = u.addr
      start = nil
      rv = Resolv::DNS.open(:nameserver_port => [[host, port]]) {|dns|
        dns.timeouts = 0.1
        start = Time.now
        dns.getresources("foo.example.org", Resolv::DNS::Resource::IN::A)
      }
      t2 = Time.now
      diff = t2 - start
      assert rv.empty?, "unexpected: #{rv.inspect} (expected empty)"
      assert_operator 0.1, :<=, diff

      rv = Resolv::DNS.open(:nameserver_port => [[host, port]]) {|dns|
        dns.timeouts = [ 0.1, 0.2 ]
        start = Time.now
        dns.getresources("foo.example.org", Resolv::DNS::Resource::IN::A)
      }
      t2 = Time.now
      diff = t2 - start
      assert rv.empty?, "unexpected: #{rv.inspect} (expected empty)"
      assert_operator 0.3, :<=, diff
    }
  end

  def test_request_id_not_leaked_with_non_ascii_name
    with_udp("127.0.0.1", 0) {|u1|
      with_udp("127.0.0.1", 0) {|u2|
        servers = [u1, u2].map {|u| _, port, _, host = u.addr; [host, port] }
        [servers[0, 1], servers].each {|nameserver_port|
          10.times {
            Resolv::DNS.open(:nameserver_port => nameserver_port, :search => [], :ndots => 1) {|dns|
              dns.timeouts = 0.01
              dns.getresources("caf\u00e9.example.org", Resolv::DNS::Resource::IN::A)
            }
          }
          nameserver_port.each {|key|
            assert_nil(Resolv::DNS::RequestID[key])
          }
        }
      }
    }
  end

  def test_allocate_request_id_when_exhausted
    key = ["192.0.2.1", 53]
    Resolv::DNS::RequestID[key] = (0..0xffff).map {|id| [id, true] }.to_h
    Timeout.timeout(5) {
      assert_raise(Resolv::ResolvError) { Resolv::DNS.allocate_request_id(*key) }
    }
  ensure
    Resolv::DNS::RequestID.delete(key)
  end

  def test_udp_readable_without_datagram
    with_udp('127.0.0.1', 0) {|u|
      _, port, _, host = u.addr
      [
        Resolv::DNS::Requester::ConnectedUDP.new(host, port),
        Resolv::DNS::Requester::UnconnectedUDP.new([host, port]),
      ].each do |requester|
        begin
          requester.lazy_initialize
          sock = requester.instance_variable_get(:@socks).first
          # Report the socket readable once, with no datagram to read.
          def sock.wait_readable(*)
            return super if @spent
            @spent = true
          end
          msg = Resolv::DNS::Message.new
          msg.rd = 1
          msg.add_question('example.org', Resolv::DNS::Resource::IN::A)
          sender = requester.sender(msg, msg, host, port)
          assert_raise(Resolv::ResolvTimeout, requester.class.name) do
            Timeout.timeout(EnvUtil.apply_timeout_scale(10)) do
              requester.request(sender, 0.2)
            end
          end
        ensure
          requester.close
        end
      end
    }
  end

  def test_no_server
    omit if /mswin/ =~ RUBY_PLATFORM && ENV.key?('GITHUB_ACTIONS') # not working from the beginning
    u = UDPSocket.new
    u.bind("127.0.0.1", 0)
    _, port, _, host = u.addr
    u.close
    # A race condition here.
    # Another program may use the port.
    # But no way to prevent it.
    begin
      Timeout.timeout(5) do
        Resolv::DNS.open(:nameserver_port => [[host, port]]) {|dns|
          assert_equal([], dns.getresources("test-no-server.example.org", Resolv::DNS::Resource::IN::A))
        }
      end
    rescue Timeout::Error
      if RUBY_PLATFORM.match?(/mingw/)
        # cannot repo locally
        omit 'Timeout Error on MinGW CI'
      else
        raise Timeout::Error
      end
    end
  end

  def test_internationalized_domain_name_query
    bug19697 = '[Bug #19697]'
    with_udp('127.0.0.1', 0) {|u|
      _, server_port, _, server_address = u.addr
      client_thread = Thread.new {
        Resolv::DNS.open(:nameserver_port => [[server_address, server_port]], :search => [], :ndots => 0) {|dns|
          dns.getresources("\uC6B0\uD3B8.\uB2F7\uCEF4", Resolv::DNS::Resource::IN::MX)
        }
      }
      server_thread = Thread.new {
        msg, (_, client_port, _, client_address) = Timeout.timeout(5) {u.recvfrom(4096)}
        query = Resolv::DNS::Message.decode(msg)
        reply = Resolv::DNS::Message.new(query.id)
        reply.qr = 1
        reply.rd = query.rd
        reply.ra = 1
        query.each_question {|name, typeclass|
          reply.add_question(name, typeclass)
        }
        u.send(reply.encode, 0, client_address, client_port)
      }
      resources = client_thread.value
      server_thread.join
      assert_equal([], resources, bug19697)
    }
  end

  def test_invalid_byte_comment
    bug9273 = '[ruby-core:59239] [Bug #9273]'
    Tempfile.create('resolv_test_dns_') do |tmpfile|
      tmpfile.print("\xff\x00\x40")
      tmpfile.close
      assert_nothing_raised(ArgumentError, bug9273) do
        Resolv::DNS::Config.parse_resolv_conf(tmpfile.path)
      end
    end
  end

  def test_resolv_conf_by_command
    Dir.mktmpdir do |dir|
      Dir.chdir(dir) do
        assert_raise(Errno::ENOENT, Errno::EINVAL) do
          Resolv::DNS::Config.parse_resolv_conf("|echo foo")
        end
      end
    end
  end

  def test_dots_diffences
    name1 = Resolv::DNS::Name.create("example.org")
    name2 = Resolv::DNS::Name.create("ex.ampl.eo.rg")
    assert_not_equal(name1, name2, "different dots")
  end

  def test_case_insensitive_name
    bug10550 = '[ruby-core:66498] [Bug #10550]'
    lower = Resolv::DNS::Name.create("ruby-lang.org")
    upper = Resolv::DNS::Name.create("Ruby-Lang.org")
    assert_equal(lower, upper, bug10550)
  end

  def test_ipv6_name
    addr = Resolv::IPv6.new("\0"*16)
    labels = addr.to_name.to_a
    expected = (['0'] * 32 + ['ip6', 'arpa']).map {|label| Resolv::DNS::Label::Str.new(label) }
    assert_equal(expected, labels)
  end

  def test_ipv6_create
    ref = '[Bug #11910] [ruby-core:72559]'
    assert_instance_of Resolv::IPv6, Resolv::IPv6.create('::1'), ref
    assert_instance_of Resolv::IPv6, Resolv::IPv6.create('::1:127.0.0.1'), ref
  end

  def test_ipv6_to_s
    test_cases = [
      ["2001::abcd:abcd:abcd", "2001::ABcd:abcd:ABCD"],
      ["2001:db8::1", "2001:db8::0:1"],
      ["::", "0:0:0:0:0:0:0:0"],
      ["2001::", "2001::0"],
      ["2001:db8:0:1:1:1:1:1", "2001:db8:0:1:1:1:1:1"], # RFC 5952 Section 4.2.2.
      ["2001:db8::1:1:1:1", "2001:db8:0:0:1:1:1:1"],
      ["1::1:0:0:0:1", "1:0:0:1:0:0:0:1"],
      ["1::1:0:0:1", "1:0:0:0:1:0:0:1"],
    ]

    test_cases.each do |expected, ipv6|
      assert_equal expected, Resolv::IPv6.create(ipv6).to_s
    end
  end

  def test_ipv6_should_be_16
    ref = '[rubygems:1626]'

    broken_message =
      "\0\0\0\0\0\0\0\0\0\0\0\1" \
      "\x03ns2\bdnsimple\x03com\x00" \
      "\x00\x1C\x00\x01\x00\x02OD" \
      "\x00\x10$\x00\xCB\x00 I\x00\x01\x00\x00\x00\x00"

    e = assert_raise_with_message(Resolv::DNS::DecodeError, /IPv6 address must be 16 bytes/, ref) do
      Resolv::DNS::Message.decode broken_message
    end
    assert_kind_of(ArgumentError, e.cause)
  end

  def test_too_big_label_address
    n = 2000
    m = Resolv::DNS::Message::MessageEncoder.new {|msg|
      2.times {
        n.times {|i| msg.put_labels(["foo#{i}"]) }
      }
    }
    Resolv::DNS::Message::MessageDecoder.new(m.to_s) {|msg|
      2.times {
        n.times {|i|
          assert_equal(["foo#{i}"], msg.get_labels.map {|label| label.to_s })
        }
      }
    }
    assert_operator(2**14, :<, m.to_s.length)
  end

  def test_too_long_address
    too_long_address_message = [0, 0, 1, 0, 0, 0].pack("n*") + "\x01x" * 129 + [0, 0, 0].pack("cnn")
    assert_raise_with_message(Resolv::DNS::DecodeError, /name label data exceed 255 octets/) do
      Resolv::DNS::Message.decode too_long_address_message
    end
  end

  # A pointer chain hidden in a carrier RR's opaque RDATA, with a second RR's
  # name pointing at its top, decodes to no labels but follows many pointers.
  def test_too_many_compression_pointers
    hops = 130
    header  = [0, 0, 0, 2, 0, 0].pack("n6")
    carrier = "\x00" + [60000, 1, 0].pack("nnN")
    chain = +"\x00"; prev = 23
    hops.times { |j| chain << [0xC000 | prev].pack("n"); prev = 24 + 2 * j }
    carrier << [chain.bytesize].pack("n") << chain
    top = 24 + 2 * (hops - 1)
    victim = [0xC000 | top].pack("n") + [60000, 1, 0, 0].pack("nnNn")
    assert_raise_with_message(Resolv::DNS::DecodeError, /too many compression pointers/) do
      Resolv::DNS::Message.decode(header + carrier + victim)
    end
  end

  # A DNS label is limited to 63 octets. [RFC 1035 2.3.4] Writing a longer label
  # through the label path must raise instead of overflowing the length octet.
  def test_put_label_rejects_label_over_63_octets
    Resolv::DNS::Message::MessageEncoder.new {|msg|
      assert_nothing_raised { msg.put_label("a" * 63) }
      assert_raise_with_message(ArgumentError, /DNS label is too long/) do
        msg.put_label("a" * 64)
      end
    }
    # put_labels drives put_label, so the same guard applies to the name path.
    Resolv::DNS::Message::MessageEncoder.new {|msg|
      assert_raise_with_message(ArgumentError, /DNS label is too long/) do
        msg.put_labels(["a" * 64])
      end
    }
  end

  # The per-label limit is an invariant of Label::Str, so no label object can
  # exist that would overflow its length octet. [RFC 1035 2.3.4]
  def test_label_str_rejects_label_over_63_octets
    assert_nothing_raised { Resolv::DNS::Label::Str.new("a" * 63) }
    assert_raise_with_message(ArgumentError, /DNS label is too long/) do
      Resolv::DNS::Label::Str.new("a" * 64)
    end
  end

  # Every way of building a name goes through Label::Str, so the paths that
  # skip Name.create are covered too.
  def test_label_length_is_enforced_on_every_construction_path
    assert_raise_with_message(ArgumentError, /DNS label is too long/) do
      Resolv::DNS::Name.new(["a" * 64])
    end
    assert_raise_with_message(ArgumentError, /DNS label is too long/) do
      Resolv::DNS::Label.split("a" * 64)
    end
    # Config#generate_candidates appends search domains with Name.new, and the
    # search list itself comes from Label.split, so a resolv.conf carrying an
    # over-long label is rejected when the config is read.
    config = Resolv::DNS::Config.new(nameserver: ['127.0.0.1'],
                                     search: ["a" * 64], ndots: 1)
    assert_raise_with_message(ArgumentError, /DNS label is too long/) do
      config.lazy_initialize
    end
  end

  def test_name_create_rejects_too_long_label
    assert_nothing_raised { Resolv::DNS::Name.create("a" * 63) }
    assert_raise_with_message(Resolv::ResolvError, /DNS label is too long/) do
      Resolv::DNS::Name.create("a" * 64)
    end
  end

  def test_name_create_rejects_empty_label
    assert_nothing_raised { Resolv::DNS::Name.create(".") }
    assert_nothing_raised { Resolv::DNS::Name.create("example.com.") }
    ["example.com..attacker.test", ".example.com", "example.com.."].each do |name|
      assert_raise_with_message(Resolv::ResolvError, /empty label/, name) do
        Resolv::DNS::Name.create(name)
      end
    end
  end

  def test_name_create_rejects_too_long_name
    # Five 63-octet labels total 321 encoded octets, over the 255 octet limit,
    # while each individual label is still valid.
    too_long = (["a" * 63] * 5).join(".")
    assert_raise_with_message(Resolv::ResolvError, /DNS name is too long/) do
      Resolv::DNS::Name.create(too_long)
    end
  end

  # A hostname is runtime data, so an over-long one has to stay rescuable the
  # way the rest of name resolution is. It reaches Name.create through
  # Config#generate_candidates, which runs outside Config#resolv's own rescue.
  def test_oversized_name_is_rescuable_as_resolv_error
    dns = Resolv::DNS.new(nameserver_port: [['127.0.0.1', 53]])
    assert_raise(Resolv::ResolvError) { dns.getaddress("a" * 64) }
    assert_raise(Resolv::ResolvError) { dns.getaddress((["a" * 63] * 5).join(".")) }
  ensure
    dns&.close
  end

  # A length octet of 64..191 is reserved, not a label length, but this decoder
  # read it as one and accepted labels no encoder should ever produce.
  # [RFC 1035 4.1.4] Rejecting them has to look like any other malformed
  # message, so the caller's rescue DecodeError still covers it.
  def test_decode_rejects_label_over_63_octets
    message = ->(n) {
      [0, 0x8180, 1, 0, 0, 0].pack("n*") +
        [n].pack("C") + ("a" * n) + "\0" + [1, 1].pack("nn")
    }
    assert_nothing_raised { Resolv::DNS::Message.decode(message.call(63)) }
    [64, 100, 191].each do |n|
      assert_raise_with_message(Resolv::DNS::DecodeError, /DNS label is too long/) do
        Resolv::DNS::Message.decode(message.call(n))
      end
    end
  end

  # The type check is a caller mistake rather than runtime data, so it keeps
  # raising ArgumentError.
  def test_name_create_still_raises_argument_error_for_wrong_type
    assert_raise_with_message(ArgumentError, /cannot interpret as DNS name/) do
      Resolv::DNS::Name.create(123)
    end
  end

  # The 255 octet limit counts the encoded form, including each label's length
  # octet and the root label's terminating zero octet. [RFC 1035 2.3.4, 3.1]
  # So the longest legal name encodes to exactly 255 octets.
  def test_name_create_total_length_boundary
    at_limit = (["a" * 63] * 3 + ["a" * 61]).join(".")
    name = Resolv::DNS::Name.create(at_limit)
    encoded = Resolv::DNS::Message::MessageEncoder.new {|msg| msg.put_name(name) }.to_s
    assert_equal(255, encoded.bytesize, "longest legal name encodes to 255 octets")

    over_limit = (["a" * 63] * 3 + ["a" * 62]).join(".")
    assert_raise_with_message(Resolv::ResolvError, /DNS name is too long/) do
      Resolv::DNS::Name.create(over_limit)
    end

    # Four 63-octet labels encode to 257 octets. Counting the presentation
    # form instead of the encoded form lets these two extra octets through.
    assert_raise_with_message(Resolv::ResolvError, /DNS name is too long/) do
      Resolv::DNS::Name.create((["a" * 63] * 4).join("."))
    end
  end

  # The decoder enforces the same limit, counted the same way.
  def test_get_labels_total_length_boundary
    encode = ->(labels) {
      Resolv::DNS::Message::MessageEncoder.new {|msg|
        msg.put_labels(labels.map {|l| Resolv::DNS::Label::Str.new(l) })
      }.to_s
    }

    at_limit = encode.call(["a" * 63] * 3 + ["a" * 61])
    assert_equal(255, at_limit.bytesize)
    Resolv::DNS::Message::MessageDecoder.new(at_limit) {|msg|
      assert_equal(4, msg.get_labels.length)
    }

    over_limit = encode.call(["a" * 63] * 4)
    assert_equal(257, over_limit.bytesize)
    assert_raise_with_message(Resolv::DNS::DecodeError, /name label data exceed 255 octets/) do
      Resolv::DNS::Message::MessageDecoder.new(over_limit) {|msg| msg.get_labels }
    end
  end

  # A single 262-octet label whose bytes start with "target\x03com\x00". The
  # old encoder wrote the length octet as 262 & 0xff == 6, so the wire bytes
  # decoded to the unrelated name "target.com" (query name confusion /
  # allowlist bypass).
  def test_encoder_rejects_label_length_wrap
    poc_label = "target".b + "\x03com\x00".b + ("a".b * 251)
    assert_equal(262, poc_label.bytesize)
    assert_equal(6, poc_label.bytesize & 0xff, "precondition: the length octet wraps to 6")

    # The bytes the buggy encoder would have emitted really do decode to a
    # different name. This is the vulnerability being fixed.
    wrapped = [poc_label.bytesize & 0xff].pack("C") + poc_label
    Resolv::DNS::Message::MessageDecoder.new(wrapped) {|msg|
      assert_equal("target.com", msg.get_labels.map(&:to_s).join("."))
    }

    # The fixed encoder refuses to emit it instead of silently wrapping, so it
    # can no longer produce "target.com" from this input.
    Resolv::DNS::Message::MessageEncoder.new {|msg|
      assert_raise_with_message(ArgumentError, /DNS label is too long/) do
        msg.put_label(poc_label)
      end
    }
    assert_raise_with_message(Resolv::ResolvError, /DNS label is too long/) do
      Resolv::DNS::Name.create(poc_label)
    end
  end

  # A character-string (e.g. TXT rdata) is prefixed by a single length octet and
  # may legitimately be up to 255 octets, so the 63 octet label limit must not
  # leak into put_string. [RFC 1035 3.3]
  def test_put_string_allows_character_string_up_to_255
    [64, 200, 255].each do |n|
      s = "a" * n
      m = Resolv::DNS::Message::MessageEncoder.new {|msg| msg.put_string(s) }
      encoded = m.to_s
      assert_equal(n, encoded.getbyte(0), "length octet for #{n} byte string")
      assert_equal(n + 1, encoded.bytesize)
      Resolv::DNS::Message::MessageDecoder.new(encoded) {|msg|
        assert_equal(s, msg.get_string)
      }
    end
  end

  def test_txt_record_roundtrip_with_long_character_strings
    txt = Resolv::DNS::Resource::IN::TXT.new("a" * 255, "b" * 64)
    m = Resolv::DNS::Message.new(0)
    m.add_answer("example.com.", 3600, txt)
    decoded = Resolv::DNS::Message.decode(m.encode)
    _, _, res = decoded.answer.first
    assert_equal(["a" * 255, "b" * 64], res.strings)
  end

  # put_string still guards against the length octet wrapping past 255 octets.
  def test_put_string_rejects_over_255_octets
    assert_raise_with_message(ArgumentError, /character-string is too long/) do
      Resolv::DNS::Message::MessageEncoder.new {|msg| msg.put_string("a" * 256) }
    end
  end

  def test_put_length16_allows_up_to_65535
    data = "a" * 0xFFFF
    encoded = Resolv::DNS::Message::MessageEncoder.new {|msg| msg.put_length16 { msg.put_bytes(data) } }.to_s
    assert_equal([0xFFFF].pack("n") + data, encoded)
  end

  def test_put_length16_rejects_over_65535
    assert_raise_with_message(ArgumentError, /data is too long/) do
      Resolv::DNS::Message::MessageEncoder.new {|msg| msg.put_length16 { msg.put_bytes("a" * 0x10000) } }
    end

    txt = Resolv::DNS::Resource::IN::TXT.new(*["a" * 255] * 257)
    m = Resolv::DNS::Message.new(0)
    m.add_answer("example.com.", 3600, txt)
    assert_raise_with_message(ArgumentError, /data is too long/) do
      m.encode
    end
  end

  def test_encode_rejects_too_many_records
    m = Resolv::DNS::Message.new(0)
    0x10000.times { m.add_question("example.com.", Resolv::DNS::Resource::IN::A) }
    assert_raise_with_message(ArgumentError, /too many records/) do
      m.encode
    end
  end

  def test_tcp_sender_rejects_message_over_65535
    server = TCPServer.new("127.0.0.1", 0)
    requester = Resolv::DNS::Requester::TCP.new("127.0.0.1", server.addr[1])
    txt = Resolv::DNS::Resource::IN::TXT.new(*["a" * 255] * 250)
    m = Resolv::DNS::Message.new(0)
    m.add_answer("example.com.", 3600, txt)
    m.add_answer("example.com.", 3600, txt)
    assert_raise_with_message(ArgumentError, /message is too long/) do
      requester.sender(m, m)
    end
  ensure
    requester&.close
    server&.close
  end

  def assert_no_fd_leak
    test = self
    dns = Resolv::DNS.singleton_class
    dns.alias_method(:__orig_bind_random_port, :bind_random_port)
    dns.define_method(:bind_random_port) {|s, *| throw(test, s)}
    begin
      socket = assert_throw(self) {yield.getname("8.8.8.8")}
    ensure
      dns.remove_method(:bind_random_port)
      dns.alias_method(:bind_random_port, :__orig_bind_random_port)
      dns.remove_method(:__orig_bind_random_port)
    end

    assert_predicate(socket, :closed?, "file descriptor leaked")
  end

  def test_no_fd_leak_connected
    assert_no_fd_leak {Resolv::DNS.new(nameserver_port: [['127.0.0.1', 53]])}
  end

  def test_no_fd_leak_unconnected
    assert_no_fd_leak {Resolv::DNS.new}
  end

  def test_each_name
    dns = Resolv::DNS.new
    def dns.each_resource(name, typeclass)
      yield typeclass.new(name)
    end

    dns.each_name('127.0.0.1') do |ptr|
      assert_equal('1.0.0.127.in-addr.arpa', ptr.to_s)
    end
    dns.each_name(Resolv::IPv4.create('127.0.0.1')) do |ptr|
      assert_equal('1.0.0.127.in-addr.arpa', ptr.to_s)
    end
    dns.each_name('::1') do |ptr|
      assert_equal('1.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.ip6.arpa', ptr.to_s)
    end
    dns.each_name(Resolv::IPv6.create('::1')) do |ptr|
      assert_equal('1.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.ip6.arpa', ptr.to_s)
    end
    dns.each_name(Resolv::DNS::Name.create('1.0.0.127.in-addr.arpa.')) do |ptr|
      assert_equal('1.0.0.127.in-addr.arpa', ptr.to_s)
    end
    assert_raise(Resolv::ResolvError) { dns.each_name('example.com') }
  end

  def test_unreachable_server
    unreachable_ip = '127.0.0.1'
    sock = UDPSocket.new
    sock.connect(unreachable_ip, 53)
    begin
      sock.send('1', 0)
    rescue Errno::ENETUNREACH, Errno::EHOSTUNREACH
    else
      omit('cannot test unreachable server, as IP used is reachable')
    end

    config = {
      :nameserver => [unreachable_ip],
      :search => ['lan'],
      :ndots => 1
    }
    r = Resolv.new([Resolv::DNS.new(config)])
    assert_equal([], r.getaddresses('www.google.com'))

    config[:raise_timeout_errors] = true
    r = Resolv.new([Resolv::DNS.new(config)])
    assert_raise(Resolv::ResolvError) { r.getaddresses('www.google.com') }
  ensure
    sock&.close
  end

  def test_multiple_servers_with_timeout_and_truncated_tcp_fallback
    begin
      OpenSSL
    rescue LoadError
      skip 'autoload problem. see [ruby-dev:45021][Bug #5786]'
    end if defined?(OpenSSL)

    num_records = 50

    with_udp_and_tcp('127.0.0.1', 0) do |u1, t1|
      with_udp_and_tcp('127.0.0.1', 0) do |u2,t2|
        u2.close # XXX: u2 UDP socket is not used, but using #with_udp_and_tcp to enable Windows EACCES workaround
        _, server1_port, _, server1_address = u1.addr
        _, server2_port, _, server2_address = t2.addr

        client_thread = Thread.new do
          Resolv::DNS.open(nameserver_port: [[server1_address, server1_port], [server2_address, server2_port]]) do |dns|
            dns.timeouts = [EnvUtil.apply_timeout_scale(0.5),
                            EnvUtil.apply_timeout_scale(1)]
            dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
          end
        end

        udp_server1_thread = Thread.new do
          msg, (_, client_port, _, client_address) = Timeout.timeout(EnvUtil.apply_timeout_scale(5)) { u1.recvfrom(4096) }
          id, word2, _qdcount, _ancount, _nscount, _arcount = msg.unpack('nnnnnn')
          opcode = (word2 & 0x7800) >> 11
          rd = (word2 & 0x0100) >> 8
          name = [3, 'foo', 7, 'example', 3, 'org', 0].pack('Ca*Ca*Ca*C')
          qr = 1
          aa = 0
          tc = 1
          ra = 1
          z = 0
          rcode = 0
          qdcount = 0
          ancount = num_records
          nscount = 0
          arcount = 0
          word2 = (qr << 15) |
                  (opcode << 11) |
                  (aa << 10) |
                  (tc << 9) |
                  (rd << 8) |
                  (ra << 7) |
                  (z << 4) |
                  rcode
          msg = [id, word2, qdcount, ancount, nscount, arcount].pack('nnnnnn')
          type = 1
          klass = 1
          ttl = 3600
          rdlength = 4
          num_records.times do |i|
            rdata = [192, 0, 2, i].pack('CCCC') # 192.0.2.x (TEST-NET address) RFC 3330
            rr = [name, type, klass, ttl, rdlength, rdata].pack('a*nnNna*')
            msg << rr
          end
          u1.send(msg[0...512], 0, client_address, client_port)
        end

        tcp_server1_thread = Thread.new do
          # Keep this socket open so that the client experiences a timeout
          t1.accept
        end

        tcp_server2_thread = Thread.new do
          ct = t2.accept
          msg = ct.recv(512)
          msg.slice!(0..1) # Size (only for TCP)
          id, word2, _qdcount, _ancount, _nscount, _arcount = msg.unpack('nnnnnn')
          rd = (word2 & 0x0100) >> 8
          opcode = (word2 & 0x7800) >> 11
          name = [3, 'foo', 7, 'example', 3, 'org', 0].pack('Ca*Ca*Ca*C')
          qr = 1
          aa = 0
          tc = 0
          ra = 1
          z = 0
          rcode = 0
          qdcount = 0
          ancount = num_records
          nscount = 0
          arcount = 0
          word2 = (qr << 15) |
                  (opcode << 11) |
                  (aa << 10) |
                  (tc << 9) |
                  (rd << 8) |
                  (ra << 7) |
                  (z << 4) |
                  rcode
          msg = [id, word2, qdcount, ancount, nscount, arcount].pack('nnnnnn')
          type = 1
          klass = 1
          ttl = 3600
          rdlength = 4
          num_records.times do |i|
            rdata = [192, 0, 2, i].pack('CCCC') # 192.0.2.x (TEST-NET address) RFC 3330
            rr = [name, type, klass, ttl, rdlength, rdata].pack('a*nnNna*')
            msg << rr
          end
          msg = "#{[msg.bytesize].pack('n')}#{msg}" # Prefix with size
          ct.send(msg, 0)
          ct.close
        end
        result, _, tcp_server1_socket, = assert_join_threads([client_thread, udp_server1_thread, tcp_server1_thread, tcp_server2_thread])
        assert_instance_of(Array, result)
        assert_equal(50, result.length)
        result.each_with_index do |rr, i|
          assert_instance_of(Resolv::DNS::Resource::IN::A, rr)
          assert_instance_of(Resolv::IPv4, rr.address)
          assert_equal("192.0.2.#{i}", rr.address.to_s)
          assert_equal(3600, rr.ttl)
        end
      ensure
        tcp_server1_socket&.close
      end
    end
  end

  def test_tcp_connection_closed_before_length
    with_tcp('127.0.0.1', 0) do |t|
      _, server_port, _, server_address = t.addr

      server_thread = Thread.new do
        ct = t.accept
        ct.recv(512)
        ct.close
      end

      client_thread = Thread.new do
        requester = Resolv::DNS::Requester::TCP.new(server_address, server_port)
        begin
          msg = Resolv::DNS::Message.new
          msg.add_question('example.org', Resolv::DNS::Resource::IN::A)
          sender = requester.sender(msg, msg)
          assert_raise(Resolv::ResolvTimeout) do
            requester.request(sender, 2)
          end
          # The peer went away, so this connection cannot carry another request.
          assert_equal(false, requester.reusable?)
        ensure
          requester.close
        end
      end

      server_thread.join
      client_thread.join
    end
  end

  def test_tcp_connection_closed_after_length
    with_tcp('127.0.0.1', 0) do |t|
      _, server_port, _, server_address = t.addr

      server_thread = Thread.new do
        ct = t.accept
        ct.recv(512)
        ct.send([100].pack('n'), 0)
        ct.close
      end

      client_thread = Thread.new do
        requester = Resolv::DNS::Requester::TCP.new(server_address, server_port)
        begin
          msg = Resolv::DNS::Message.new
          msg.add_question('example.org', Resolv::DNS::Resource::IN::A)
          sender = requester.sender(msg, msg)
          assert_raise(Resolv::ResolvTimeout) do
            requester.request(sender, 2)
          end
        ensure
          requester.close
        end
      end

      server_thread.join
      client_thread.join
    end
  end

  def test_tcp_connection_closed_with_partial_length_prefix
    with_tcp('127.0.0.1', 0) do |t|
      _, server_port, _, server_address = t.addr

      server_thread = Thread.new do
        ct = t.accept
        ct.recv(512)
        ct.write "A" # 1 byte
        ct.close
      end

      client_thread = Thread.new do
        requester = Resolv::DNS::Requester::TCP.new(server_address, server_port)
        begin
          msg = Resolv::DNS::Message.new
          msg.add_question('example.org', Resolv::DNS::Resource::IN::A)
          sender = requester.sender(msg, msg)
          assert_raise(Resolv::ResolvTimeout) do
            requester.request(sender, 2)
          end
        ensure
          requester.close
        end
      end

      server_thread.join
      client_thread.join
    end
  end

  def test_tcp_connection_closed_with_partial_message_body
    with_tcp('127.0.0.1', 0) do |t|
      _, server_port, _, server_address = t.addr

      server_thread = Thread.new do
        ct = t.accept
        ct.recv(512)
        ct.write([10].pack('n')) # length 10
        ct.write "12345" # 5 bytes (partial)
        ct.close
      end

      client_thread = Thread.new do
        requester = Resolv::DNS::Requester::TCP.new(server_address, server_port)
        begin
          msg = Resolv::DNS::Message.new
          msg.add_question('example.org', Resolv::DNS::Resource::IN::A)
          sender = requester.sender(msg, msg)
          assert_raise(Resolv::ResolvTimeout) do
            requester.request(sender, 2)
          end
        ensure
          requester.close
        end
      end

      server_thread.join
      client_thread.join
    end
  end

  def accept_within_timeout(t)
    Timeout.timeout(EnvUtil.apply_timeout_scale(10)) { t.accept }
  end

  # Closes +sock+ so that the peer sees a reset rather than an orderly close.
  def reset_connection(sock)
    sock.setsockopt(Socket::Option.linger(true, 0))
    sock.close
  end

  # Answers one query on +u+ with an empty reply that has TC set, asking the
  # client to retry the same nameserver over TCP.
  def answer_truncated(u)
    msg, (_, client_port, _, client_address) =
      Timeout.timeout(EnvUtil.apply_timeout_scale(10)) { u.recvfrom(4096) }
    id, word2, = msg.unpack('nnnnnn')
    opcode = (word2 & 0x7800) >> 11
    rd = (word2 & 0x0100) >> 8
    qr = 1
    tc = 1
    ra = 1
    word2 = (qr << 15) | (opcode << 11) | (tc << 9) | (rd << 8) | (ra << 7)
    u.send([id, word2, 0, 0, 0, 0].pack('nnnnnn'), 0, client_address, client_port)
  end

  # Reads one length prefixed DNS message from +sock+.
  def read_framed_query(sock)
    len_data = sock.read(2)
    flunk('the client closed the connection before sending a query') unless len_data&.bytesize == 2
    Resolv::DNS::Message.decode(sock.read(len_data.unpack('n')[0]))
  end

  # Builds the encoded reply answering +query+ with a single A record.
  def reply_for_query(query, address)
    reply = Resolv::DNS::Message.new(query.id)
    reply.qr = 1
    reply.rd = query.rd
    reply.ra = 1
    query.each_question do |name, typeclass|
      reply.add_question(name, typeclass)
      reply.add_answer(name, 3600, Resolv::DNS::Resource::IN::A.new(address))
    end
    reply.encode
  end

  def framed(encoded)
    [encoded.bytesize].pack('n') << encoded
  end

  # Runs a TCP server which replies with +reply+ and then keeps the connection
  # open until the client side is done, so that only the timeout can end the
  # request.
  def with_tcp_server_keeping_connection_open(reply)
    with_tcp('127.0.0.1', 0) do |t|
      _, server_port, _, server_address = t.addr
      done = Thread::Queue.new

      server_thread = Thread.new do
        ct = accept_within_timeout(t)
        begin
          ct.recv(512)
          ct.write(reply)
          done.pop
        ensure
          ct.close
        end
      end

      client_thread = Thread.new do
        begin
          yield server_address, server_port
        ensure
          done.push(true)
        end
      end

      assert_join_threads([client_thread, server_thread])
    end
  end

  def request_over_tcp(server_address, server_port, tout)
    requester = Resolv::DNS::Requester::TCP.new(server_address, server_port)
    begin
      msg = Resolv::DNS::Message.new
      msg.add_question('example.org', Resolv::DNS::Resource::IN::A)
      sender = requester.sender(msg, msg)
      Timeout.timeout(EnvUtil.apply_timeout_scale(10)) do
        requester.request(sender, EnvUtil.apply_timeout_scale(tout))
      end
    ensure
      requester.close
    end
  end

  def test_tcp_partial_length_prefix_kept_open
    with_tcp_server_keeping_connection_open("\x00") do |server_address, server_port|
      assert_raise(Resolv::ResolvTimeout) do
        request_over_tcp(server_address, server_port, 0.5)
      end
    end
  end

  def test_tcp_partial_message_body_kept_open
    reply = [10].pack('n') << '12345' # 5 bytes of a 10 byte message
    with_tcp_server_keeping_connection_open(reply) do |server_address, server_port|
      assert_raise(Resolv::ResolvTimeout) do
        request_over_tcp(server_address, server_port, 0.5)
      end
    end
  end

  def test_tcp_complete_reply_kept_open
    with_tcp('127.0.0.1', 0) do |t|
      _, server_port, _, server_address = t.addr
      done = Thread::Queue.new

      server_thread = Thread.new do
        ct = accept_within_timeout(t)
        begin
          ct.write(framed(reply_for_query(read_framed_query(ct), '192.0.2.1')))
          done.pop
        ensure
          ct.close
        end
      end

      client_thread = Thread.new do
        begin
          reply, = request_over_tcp(server_address, server_port, 2)
          assert_equal(1, reply.answer.length)
          assert_equal('192.0.2.1', reply.answer[0][2].address.to_s)
        ensure
          done.push(true)
        end
      end

      assert_join_threads([client_thread, server_thread])
    end
  end

  def test_tcp_reply_arriving_in_two_chunks
    with_tcp('127.0.0.1', 0) do |t|
      _, server_port, _, server_address = t.addr
      done = Thread::Queue.new

      server_thread = Thread.new do
        ct = accept_within_timeout(t)
        begin
          reply = framed(reply_for_query(read_framed_query(ct), '192.0.2.1'))
          ct.write(reply.byteslice(0, 6))
          sleep EnvUtil.apply_timeout_scale(0.2)
          ct.write(reply.byteslice(6..-1))
          done.pop
        ensure
          ct.close
        end
      end

      client_thread = Thread.new do
        begin
          reply, = request_over_tcp(server_address, server_port, 2)
          assert_equal(1, reply.answer.length)
          assert_equal('192.0.2.1', reply.answer[0][2].address.to_s)
        ensure
          done.push(true)
        end
      end

      assert_join_threads([client_thread, server_thread])
    end
  end

  def test_truncated_tcp_fallback_with_partial_message_body_kept_open
    with_udp_and_tcp('127.0.0.1', 0) do |u, t|
      _, server_port, _, server_address = u.addr
      done = Thread::Queue.new

      client_thread = Thread.new do
        begin
          dns = Resolv::DNS.new(nameserver_port: [[server_address, server_port]],
                                raise_timeout_errors: true)
          begin
            dns.timeouts = EnvUtil.apply_timeout_scale(0.5)
            assert_raise(Resolv::ResolvError) do
              Timeout.timeout(EnvUtil.apply_timeout_scale(10)) do
                dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
              end
            end
          ensure
            dns.close
          end
        ensure
          done.push(true)
        end
      end

      udp_server_thread = Thread.new { answer_truncated(u) }

      tcp_server_thread = Thread.new do
        ct = accept_within_timeout(t)
        begin
          ct.recv(512)
          ct.write([10].pack('n') << '12345') # 5 bytes of a 10 byte message
          done.pop
        ensure
          ct.close
        end
      end

      assert_join_threads([client_thread, udp_server_thread, tcp_server_thread])
    end
  end

  # A frame read that gives up part way through a frame leaves the stream
  # between frame boundaries, so the retry has to start from a new connection.
  def test_truncated_tcp_fallback_retries_on_a_new_connection
    with_udp_and_tcp('127.0.0.1', 0) do |u, t|
      _, server_port, _, server_address = u.addr

      client_thread = Thread.new do
        Resolv::DNS.open(nameserver_port: [[server_address, server_port]],
                         raise_timeout_errors: true) do |dns|
          dns.timeouts = [EnvUtil.apply_timeout_scale(1),
                          EnvUtil.apply_timeout_scale(3)]
          Timeout.timeout(EnvUtil.apply_timeout_scale(20)) do
            dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
          end
        end
      end

      udp_server_thread = Thread.new { answer_truncated(u) }

      tcp_server_thread = Thread.new do
        partial = accept_within_timeout(t)
        begin
          read_framed_query(partial)
          partial.write([45].pack('n') << 'abcdef') # 6 bytes of a 45 byte message
          complete = accept_within_timeout(t)
          begin
            complete.write(framed(reply_for_query(read_framed_query(complete), '192.0.2.1')))
          ensure
            complete.close
          end
        ensure
          partial.close
        end
      end

      result, = assert_join_threads([client_thread, udp_server_thread, tcp_server_thread])
      assert_equal(['192.0.2.1'], result.map {|rr| rr.address.to_s })
    end
  end

  # A timeout with no bytes read leaves the stream on a frame boundary, so the
  # retry keeps the connection.  The reply below only ever reaches the client if
  # the second attempt reuses the socket the first one opened.
  def test_truncated_tcp_fallback_keeps_the_connection_when_nothing_arrived
    with_udp_and_tcp('127.0.0.1', 0) do |u, t|
      _, server_port, _, server_address = u.addr
      done = Thread::Queue.new

      client_thread = Thread.new do
        begin
          Resolv::DNS.open(nameserver_port: [[server_address, server_port]],
                           raise_timeout_errors: true) do |dns|
            dns.timeouts = [EnvUtil.apply_timeout_scale(0.5),
                            EnvUtil.apply_timeout_scale(5)]
            Timeout.timeout(EnvUtil.apply_timeout_scale(20)) do
              dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
            end
          end
        ensure
          done.push(true)
        end
      end

      udp_server_thread = Thread.new { answer_truncated(u) }

      tcp_server_thread = Thread.new do
        ct = accept_within_timeout(t)
        begin
          query = read_framed_query(ct)
          # Stay silent past the first interval, then answer on this connection.
          # It has to stay open until the client is done: the retry resends the
          # query, and closing with that still unread would discard the reply.
          sleep EnvUtil.apply_timeout_scale(1)
          ct.write(framed(reply_for_query(query, '192.0.2.1')))
          done.pop
        ensure
          ct.close
        end
      end

      result, = assert_join_threads([client_thread, udp_server_thread, tcp_server_thread])
      assert_equal(['192.0.2.1'], result.map {|rr| rr.address.to_s })
    end
  end

  # A peer that goes away while another nameserver is being tried leaves a
  # socket nobody is watching, so the loss only surfaces when the next request
  # is written to it.  That write has to be reported the way a timeout is, or
  # the nameservers left to try never get their turn.
  def test_tcp_peer_lost_while_idle_falls_back_to_the_next_nameserver
    with_udp_and_tcp('127.0.0.1', 0) do |u1, t1|
      with_udp_and_tcp('127.0.0.1', 0) do |u2, t2|
        u2.close # only the TCP side of the second nameserver is used
        _, server1_port, _, server1_address = u1.addr
        _, server2_port, _, server2_address = t2.addr
        moved_on = Thread::Queue.new
        done = Thread::Queue.new

        client_thread = Thread.new do
          begin
            Resolv::DNS.open(nameserver_port: [[server1_address, server1_port],
                                               [server2_address, server2_port]],
                             raise_timeout_errors: true) do |dns|
              dns.timeouts = [EnvUtil.apply_timeout_scale(0.5),
                              EnvUtil.apply_timeout_scale(5)]
              Timeout.timeout(EnvUtil.apply_timeout_scale(20)) do
                dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
              end
            end
          ensure
            done.push(true)
          end
        end

        udp_server1_thread = Thread.new { answer_truncated(u1) }

        tcp_server1_thread = Thread.new do
          ct = accept_within_timeout(t1)
          read_framed_query(ct)
          moved_on.pop # the client is waiting on the other nameserver by now
          reset_connection(ct)
        end

        tcp_server2_thread = Thread.new do
          ct = accept_within_timeout(t2)
          begin
            read_framed_query(ct)
            moved_on.push(true)
            # Answer the retry only, so that reaching this reply means the
            # write to the first nameserver was survived rather than skipped.
            query = Timeout.timeout(EnvUtil.apply_timeout_scale(10)) { read_framed_query(ct) }
            ct.write(framed(reply_for_query(query, '192.0.2.1')))
            done.pop
          ensure
            ct.close
          end
        end

        result, = assert_join_threads([client_thread, udp_server1_thread,
                                       tcp_server1_thread, tcp_server2_thread])
        assert_equal(['192.0.2.1'], result.map {|rr| rr.address.to_s })
      end
    end
  end

  # The write that failed leaves the socket dead, so the round after it has to
  # start from a new connection.  The reply below only reaches the client if it
  # does.
  def test_tcp_peer_lost_while_idle_is_not_used_again
    with_udp_and_tcp('127.0.0.1', 0) do |u1, t1|
      with_udp_and_tcp('127.0.0.1', 0) do |u2, t2|
        u2.close # only the TCP side of the second nameserver is used
        _, server1_port, _, server1_address = u1.addr
        _, server2_port, _, server2_address = t2.addr
        moved_on = Thread::Queue.new
        done = Thread::Queue.new

        client_thread = Thread.new do
          begin
            Resolv::DNS.open(nameserver_port: [[server1_address, server1_port],
                                               [server2_address, server2_port]],
                             raise_timeout_errors: true) do |dns|
              dns.timeouts = [EnvUtil.apply_timeout_scale(0.5),
                              EnvUtil.apply_timeout_scale(0.5),
                              EnvUtil.apply_timeout_scale(5)]
              Timeout.timeout(EnvUtil.apply_timeout_scale(20)) do
                dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
              end
            end
          ensure
            done.close
          end
        end

        udp_server1_thread = Thread.new { answer_truncated(u1) }

        tcp_server1_thread = Thread.new do
          lost = accept_within_timeout(t1)
          read_framed_query(lost)
          moved_on.pop # the client is waiting on the other nameserver by now
          reset_connection(lost)
          fresh = accept_within_timeout(t1)
          begin
            fresh.write(framed(reply_for_query(read_framed_query(fresh), '192.0.2.1')))
            done.pop
          ensure
            fresh.close
          end
        end

        tcp_server2_thread = Thread.new do
          ct = accept_within_timeout(t2)
          begin
            read_framed_query(ct)
            moved_on.push(true)
            done.pop # never answer, but stay open so the retries are read
          ensure
            ct.close
          end
        end

        result, = assert_join_threads([client_thread, udp_server1_thread,
                                       tcp_server1_thread, tcp_server2_thread])
        assert_equal(['192.0.2.1'], result.map {|rr| rr.address.to_s })
      end
    end
  end

  # Fills the accept queue of +t+ so that a further connection attempt to it
  # is left waiting, as Linux does by dropping the SYN.  Omits the test where
  # the kernel completes or refuses such an attempt instead.
  def with_accept_queue_full(t)
    _, port, _, address = t.addr
    sockaddr = Socket.sockaddr_in(port, address)
    queued = []
    begin
      8.times do
        s = Socket.new(:INET, :STREAM)
        queued << s
        begin
          next unless s.connect_nonblock(sockaddr, exception: false) == :wait_writable
        rescue SystemCallError
          next
        end
        return yield unless s.wait_writable(EnvUtil.apply_timeout_scale(0.5))
      end
      omit('cannot leave a connection attempt waiting')
    ensure
      queued.each(&:close)
    end
  end

  def test_truncated_tcp_fallback_gives_up_connecting_after_the_timeout
    with_udp_and_tcp('127.0.0.1', 0) do |u, t|
      _, server_port, _, server_address = u.addr
      with_accept_queue_full(t) do
        client_thread = Thread.new do
          Resolv::DNS.open(nameserver_port: [[server_address, server_port]],
                           raise_timeout_errors: true) do |dns|
            dns.timeouts = EnvUtil.apply_timeout_scale(0.5)
            assert_raise(Resolv::ResolvError) do
              Timeout.timeout(EnvUtil.apply_timeout_scale(10)) do
                dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
              end
            end
          end
        end

        udp_server_thread = Thread.new { answer_truncated(u) }

        assert_join_threads([client_thread, udp_server_thread])
      end
    end
  end

  def test_truncated_tcp_fallback_moves_on_when_connecting_times_out
    with_udp_and_tcp('127.0.0.1', 0) do |u1, t1|
      with_udp_and_tcp('127.0.0.1', 0) do |u2, t2|
        u2.close # only the TCP side of the second nameserver is used
        _, server1_port, _, server1_address = u1.addr
        _, server2_port, _, server2_address = t2.addr
        with_accept_queue_full(t1) do
          done = Thread::Queue.new

          client_thread = Thread.new do
            begin
              Resolv::DNS.open(nameserver_port: [[server1_address, server1_port],
                                                 [server2_address, server2_port]],
                               raise_timeout_errors: true) do |dns|
                dns.timeouts = [EnvUtil.apply_timeout_scale(0.5),
                                EnvUtil.apply_timeout_scale(5)]
                Timeout.timeout(EnvUtil.apply_timeout_scale(10)) do
                  dns.getresources('foo.example.org', Resolv::DNS::Resource::IN::A)
                end
              end
            ensure
              done.push(true)
            end
          end

          udp_server1_thread = Thread.new { answer_truncated(u1) }

          tcp_server2_thread = Thread.new do
            ct = accept_within_timeout(t2)
            begin
              ct.write(framed(reply_for_query(read_framed_query(ct), '192.0.2.1')))
              done.pop
            ensure
              ct.close
            end
          end

          result, = assert_join_threads([client_thread, udp_server1_thread,
                                         tcp_server2_thread])
          assert_equal(['192.0.2.1'], result.map {|rr| rr.address.to_s })
        end
      end
    end
  end
end
