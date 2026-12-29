# frozen_string_literal: true

require "bundler/fetcher/gem_remote_fetcher"

Bundler::TestCase.describe Bundler::Fetcher::Index do
  let(:downloader)  { nil }
  let(:remote)      { Bundler::Source::Rubygems::Remote.new(remote_uri) }
  let(:remote_uri)  { Gem::URI("http://#{userinfo}remote-uri.org") }
  let(:userinfo)    { "" }
  let(:display_uri) { "http://sample_uri.com" }
  let(:gem_names)   { %w[foo bar] }
  let(:gem_remote_fetcher) { Bundler::Fetcher::GemRemoteFetcher.new }

  subject { described_class.new(downloader, remote, display_uri, gem_remote_fetcher) }

  it "fetches and returns the list of remote specs" do
    foo = ["foo", Gem::Version.new("1.0"), "ruby"]
    bar = ["bar", Gem::Version.new("2.0.pre"), "ruby"]
    fake_server(
      "/specs.4.8.gz" => Gem::Util.gzip(Marshal.dump([foo])),
      "/prerelease_specs.4.8.gz" => Gem::Util.gzip(Marshal.dump([bar]))
    )

    expect(subject.specs(gem_names)).to eq([foo, bar])
  end

  context "error handling" do
    before { fake_server("/specs.4.8.gz" => response) }

    context "when certificate verify failed" do
      let(:response) { OpenSSL::SSL::SSLError.new("certificate verify failed") }

      it "should raise a Bundler::Fetcher::CertificateFailureError" do
        expect { subject.specs(gem_names) }.to raise_error(Bundler::Fetcher::CertificateFailureError,
          %r{Could not verify the SSL certificate for http://sample_uri.com})
      end
    end

    context "when a 401 response occurs" do
      let(:response) { 401 }

      it "should raise a Bundler::Fetcher::AuthenticationRequiredError" do
        expect { subject.specs(gem_names) }.to raise_error(Bundler::Fetcher::AuthenticationRequiredError,
          %r{Authentication is required for http://remote-uri.org})
      end

      context "and there was userinfo" do
        let(:userinfo) { "user:pass@" }

        it "should raise a Bundler::Fetcher::BadAuthenticationError" do
          expect { subject.specs(gem_names) }.to raise_error(Bundler::Fetcher::BadAuthenticationError,
            %r{Bad username or password for http://user@remote-uri.org})
        end
      end
    end

    context "when a 403 response occurs" do
      let(:response) { 403 }

      it "should raise a Bundler::Fetcher::AuthenticationForbiddenError" do
        expect { subject.specs(gem_names) }.to raise_error(Bundler::Fetcher::AuthenticationForbiddenError,
          %r{Access token could not be authenticated for http://remote-uri.org})
      end
    end

    context "any other message is returned" do
      let(:response) { 500 }

      it "should raise a Bundler::HTTPError" do
        expect { subject.specs(gem_names) }.to raise_error(Bundler::HTTPError, "Could not fetch specs from http://sample_uri.com due to underlying error <Bad response Internal Server Error 500 (http://remote-uri.org/specs.4.8.gz)>")
      end
    end
  end
end
