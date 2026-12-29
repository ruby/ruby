# frozen_string_literal: true

# load CompactIndexClient upfront to prevent thread safety issues during parallel specs
require "rubygems/compact_index_client"

Bundler::TestCase.describe Bundler::Fetcher::CompactIndex do
  let(:downloader) { Bundler::Fetcher::Downloader.new(Bundler::Fetcher::ConnectionPools.new(size: 1, timeout: 1), 5) }
  let(:display_uri) { Gem::URI("http://sampleuri.com") }
  let(:remote)      { Bundler::Source::Rubygems::Remote.new(display_uri) }
  let(:gem_remote_fetcher) { nil }
  let(:compact_index) { described_class.new(downloader, remote, display_uri, gem_remote_fetcher) }

  before do
    info = "---\n1 |\n"
    fake_server(
      "/versions" => "created_at: 2026-01-01T00:00:00Z\n---\nlskdjf 1 #{Digest::MD5.hexdigest(info)}\n",
      "/info/lskdjf" => info
    )
  end

  describe "#specs_for_names" do
    let(:thread_list) { Thread.list.select {|thread| thread.status == "run" } }
    let(:thread_inspection) { thread_list.map {|th| "  * #{th}:\n    #{th.backtrace_locations.join("\n    ")}" }.join("\n") }

    it "has only one thread open at the end of the run" do
      compact_index.specs_for_names(["lskdjf"])

      thread_count = thread_list.count
      expect(thread_count).to eq(1), "Expected 1 active thread after `#specs_for_names`, but found #{thread_count}. In particular, found:\n#{thread_inspection}"
    end

    it "stops its worker threads" do
      threads = Thread.list
      compact_index.specs_for_names(["lskdjf"])
      expect(Thread.list - threads).to be_empty
    end

    describe "#available?" do
      it "returns true" do
        expect(compact_index).to be_available
      end

      context "when OpenSSL is FIPS-enabled" do
        def remove_cached_md5_availability
          return unless Bundler::SharedHelpers.instance_variable_defined?(:@md5_available)
          Bundler::SharedHelpers.remove_instance_variable(:@md5_available)
        end

        before do
          remove_cached_md5_availability
        end

        after { remove_cached_md5_availability }

        context "when FIPS-mode is active" do
          before do
            @digests = stub!(OpenSSL::Digest, :digest) { raise OpenSSL::Digest::DigestError }
          end

          it "returns false" do
            expect(compact_index).to_not be_available
            expect(@digests).to eq([["MD5", ""]])
          end
        end

        it "returns true" do
          expect(compact_index).to be_available
        end
      end
    end

    context "logging" do
      context "with debug on" do
        it "should log at info level" do
          ui = record_ui(debug: true) { compact_index.specs_for_names(["lskdjf"]) }
          expect(ui.messages(:debug).grep_v(/\AHTTP /)).to eq(['Looking up gems ["lskdjf"]'])
        end
      end

      context "with debug off" do
        it "should log at info level" do
          ui = record_ui(debug: false) { compact_index.specs_for_names(["lskdjf"]) }
          expect(ui.calls(:info)).to eq([[".", false]])
        end
      end
    end
  end
end
