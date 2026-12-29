# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.24)
set(commit c553ef4d60c00a4f5fd16c9fe017f569001589ff)
set(sha 169c45f707f9d14c5c080483244ae8841afe79a8bd3bc113dfe63933a1300247)
if(NOT STAGE OR NOT PLATFORMS OR NOT GIT OR NOT DOTNET)
    message(FATAL_ERROR "Build this script through boot_bundle_workshop")
endif()
file(MAKE_DIRECTORY "${STAGE}")
file(DOWNLOAD "https://codeload.github.com/SteamRE/DepotDownloader/tar.gz/${commit}"
    "${STAGE}/${commit}.tar.gz" EXPECTED_HASH "SHA256=${sha}" TLS_VERIFY ON TIMEOUT 120)
set(source "${STAGE}/DepotDownloader")
file(REMOVE_RECURSE "${source}")
file(ARCHIVE_EXTRACT INPUT "${STAGE}/${commit}.tar.gz" DESTINATION "${STAGE}")
file(RENAME "${STAGE}/DepotDownloader-${commit}" "${source}")
foreach(patch IN ITEMS depot-downloader desktop-helper)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${STAGE}"
        "${GIT}" -c core.autocrlf=false apply --unidiff-zero --whitespace=nowarn "${CMAKE_CURRENT_LIST_DIR}/${patch}.patch"
        WORKING_DIRECTORY "${source}" COMMAND_ERROR_IS_FATAL ANY)
endforeach()
file(COPY_FILE "${source}/LICENSE" "${STAGE}/DepotDownloader-LICENSE")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar czf DepotDownloader-source.tar.gz DepotDownloader
    WORKING_DIRECTORY "${STAGE}" COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "," ";" rids "${PLATFORMS}")
foreach(rid IN LISTS rids)
    string(REGEX REPLACE "^.*-" "" arch "${rid}")
    execute_process(COMMAND "${DOTNET}" publish DepotDownloader/DepotDownloader.csproj
        --disable-build-servers -c Release -r "${rid}" --self-contained
        -p:PublishSingleFile=true -p:EnableCompressionInSingleFile=true
        -p:IncludeNativeLibrariesForSelfExtract=true -p:DebugType=embedded
        -o "${STAGE}/${rid}" WORKING_DIRECTORY "${source}" COMMAND_ERROR_IS_FATAL ANY)
    if(rid MATCHES "^osx-")
        set(program "${STAGE}/SteamWorkshop-${arch}")
        file(COPY_FILE "${STAGE}/${rid}/DepotDownloader" "${program}")
        file(CHMOD "${program}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
        execute_process(COMMAND codesign --force --sign - "${program}" COMMAND_ERROR_IS_FATAL ANY)
    else()
        file(COPY_FILE "${STAGE}/${rid}/DepotDownloader.exe" "${STAGE}/SteamWorkshop-${arch}.exe")
    endif()
endforeach()
