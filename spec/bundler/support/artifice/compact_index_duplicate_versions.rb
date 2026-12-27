# frozen_string_literal: true

require_relative "helpers/compact_index"

class CompactIndexDuplicateVersions < CompactIndexAPI
  get "/info/:name" do
    etag_response do
      gem = gems.find {|g| g.name == params[:name] }
      versions = gem ? gem.versions : []
      # This generates the hexdigest "2222222222222222222222222222222222222222222222222222222222222222"
      duplicates = versions.map {|v| v.dup.tap {|d| d.checksum = "IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI=" } }
      VendoredCompactIndex.info(duplicates + versions)
    end
  end
end

require_relative "helpers/artifice"

Artifice.activate_with(CompactIndexDuplicateVersions)
