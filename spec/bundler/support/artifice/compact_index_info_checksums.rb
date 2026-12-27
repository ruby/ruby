# frozen_string_literal: true

require_relative "helpers/compact_index"

class CompactIndexInfoChecksums < CompactIndexAPI
  get "/versions" do
    etag_response do
      gems.each do |gem|
        gem.versions.last.info_checksum = Digest::MD5.hexdigest(VendoredCompactIndex.info(gem.versions))
      end
      file = tmp("versions.list")
      FileUtils.rm_f(file)
      file = VendoredCompactIndex::VersionsFile.new(file.to_s)
      file.create(gems)
      file.contents
    end
  end
end

require_relative "helpers/artifice"

Artifice.activate_with(CompactIndexInfoChecksums)
