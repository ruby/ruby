# frozen_string_literal: true

require "bundler/fetcher"
require Spec::Path.rubygems_test_dir.join("pem_utilities")
require Spec::Path.rubygems_test_dir.join("local_ssl_server_utilities")

Bundler::TestCase.describe "Bundler::Fetcher local SSL server", if: Gem::HAVE_OPENSSL do
  include Gem::LocalSSLServerUtilities

  before do
    initialize_ssl_server
  end

  after do
    stop_ssl_server
  end

  describe "#connection" do
    context "non-PQC" do
      it "connects" do
        ssl_server = start_ssl_server
        Bundler.settings.temporary(ssl_ca_cert: Gem::PEMUtilities::CA_CERT_FILE)
        response = fetch_path("https://localhost:#{ssl_server.addr[1]}/yaml")
        expect(response.code).to eq("200")
      end

      it "connects with client cert auth" do
        ssl_server = start_ssl_server(
          verify_mode: OpenSSL::SSL::VERIFY_PEER | OpenSSL::SSL::VERIFY_FAIL_IF_NO_PEER_CERT
        )
        Bundler.settings.temporary(ssl_ca_cert: Gem::PEMUtilities::CA_CERT_FILE)
        Bundler.settings.temporary(ssl_client_cert: Gem::PEMUtilities::CLIENT_FILE)
        response = fetch_path("https://localhost:#{ssl_server.addr[1]}/yaml")
        expect(response.code).to eq("200")
      end
    end

    context "PQC" do
      before do
        skip_unless_support_pqc
      end

      it "connects" do
        ssl_server = start_ssl_server(mode: :pqc)
        Bundler.settings.temporary(ssl_ca_cert: Gem::PEMUtilities::MLDSA65_CA_CERT_FILE)
        response = fetch_path("https://localhost:#{ssl_server.addr[1]}/yaml")
        expect(response.code).to eq("200")
      end

      it "connects with client cert auth" do
        ssl_server = start_ssl_server(
          mode: :pqc,
          verify_mode: OpenSSL::SSL::VERIFY_PEER | OpenSSL::SSL::VERIFY_FAIL_IF_NO_PEER_CERT
        )
        Bundler.settings.temporary(ssl_ca_cert: Gem::PEMUtilities::MLDSA65_CA_CERT_FILE)
        Bundler.settings.temporary(ssl_client_cert: Gem::PEMUtilities::MLDSA65_CLIENT_FILE)
        response = fetch_path("https://localhost:#{ssl_server.addr[1]}/yaml")
        expect(response.code).to eq("200")
      end
    end
  end

  def fetch_path(uri)
    uri = Gem::URI(uri)
    remote = Bundler::Source::Rubygems::Remote.new(uri)
    fetcher = Bundler::Fetcher.new(remote)

    connection = fetcher.send(:connection)
    connection.request(uri)
  end

  def skip_unless_support_pqc
    without_pqc_support do |message|
      skip message
    end
  end
end
