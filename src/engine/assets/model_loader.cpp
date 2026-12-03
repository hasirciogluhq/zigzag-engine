#include "engine/assets/model_loader.hpp"

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include "engine/interface/i_files.hpp"

#include <span>

namespace zigzag::model_loader {

std::expected<const aiScene*, std::string> readScene(Assimp::Importer& importer, const std::string& path, unsigned flags) {
    const ReadResult_t bytes = files::read(path);
    if (!bytes) {
        return std::unexpected("asset not found: " + path + " (" + bytes.error() + ")");
    }
    const std::size_t dot = path.rfind('.');
    const std::string hint = dot == std::string::npos ? std::string{} : path.substr(dot + 1);
    const aiScene* scene = importer.ReadFileFromMemory(bytes->data(), bytes->size(), flags, hint.c_str());
    if (scene == nullptr || scene->mRootNode == nullptr || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) != 0) {
        return std::unexpected(path + ": " + importer.GetErrorString());
    }
    return scene;
}

std::expected<MeshData_t, std::string> load(const std::string& path) {
    Assimp::Importer importer;
    const auto read = readScene(
        importer, path, aiProcess_Triangulate | aiProcess_GenSmoothNormals | aiProcess_JoinIdenticalVertices | aiProcess_ImproveCacheLocality);
    if (!read) {
        return std::unexpected(read.error());
    }
    const aiScene* scene = *read;

    MeshData_t mesh;
    mesh.name = path;
    for (const aiMesh* src : std::span{scene->mMeshes, scene->mNumMeshes}) {
        const auto vertexBase = static_cast<uint32_t>(mesh.vertices.size());
        for (unsigned int i = 0; i < src->mNumVertices; ++i) {
            Vertex_t vertex;
            vertex.position = {src->mVertices[i].x, src->mVertices[i].y, src->mVertices[i].z};
            if (src->HasNormals()) {
                vertex.normal = {src->mNormals[i].x, src->mNormals[i].y, src->mNormals[i].z};
            }
            if (src->HasTextureCoords(0)) {
                vertex.uv = {src->mTextureCoords[0][i].x, src->mTextureCoords[0][i].y};
            }
            mesh.vertices.push_back(vertex);
        }
        for (const aiFace& face : std::span{src->mFaces, src->mNumFaces}) {
            for (unsigned int index : std::span{face.mIndices, face.mNumIndices}) {
                mesh.indices.push_back(vertexBase + index);
            }
        }
    }
    return mesh;
}

}  // namespace zigzag::model_loader
