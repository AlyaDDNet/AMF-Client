#include <engine/client/backend/glsl_shader_compiler.h>

#include "test.h"

TEST(GLSLShaderCompiler, LegacyDesktopSyntaxAndTextureTargets)
{
	CGLSLCompiler Compiler(2, 1, 0, false, 0.0f);
	std::string Line;
	Compiler.ParseLine(Line, "layout(location = 0) in vec2 aPos;", CGLSLCompiler::EShaderType::VERTEX);
	EXPECT_EQ(Line, "attribute vec2 aPos;");

	Line.clear();
	Compiler.ParseLine(Line, "out vec4 FragClr;", CGLSLCompiler::EShaderType::FRAGMENT);
	EXPECT_TRUE(Line.empty());

	Line.clear();
	Compiler.ParseLine(Line, "FragClr = texture(tex, uv);", CGLSLCompiler::EShaderType::FRAGMENT);
	EXPECT_EQ(Line, "gl_FragColor = texture2D(tex, uv);");

	Line.clear();
	Compiler.ParseLine(Line, "texture(tex, uv)", CGLSLCompiler::EShaderType::FRAGMENT);
	EXPECT_EQ(Line, "texture2D(tex, uv)");

	Compiler.SetTextureReplaceType(CGLSLCompiler::ETextureReplaceType::TEXTURE_3D);
	Line.clear();
	Compiler.ParseLine(Line, "texture(tex, uv)", CGLSLCompiler::EShaderType::FRAGMENT);
	EXPECT_EQ(Line, "texture3D(tex, uv)");

	Compiler.SetTextureReplaceType(CGLSLCompiler::ETextureReplaceType::TEXTURE_2D_ARRAY);
	Line.clear();
	Compiler.ParseLine(Line, "texture(tex, uv)", CGLSLCompiler::EShaderType::FRAGMENT);
	EXPECT_EQ(Line, "texture2DArray(tex, uv)");
}

TEST(GLSLShaderCompiler, ModernDesktopKeepsModernSyntax)
{
	CGLSLCompiler Compiler(3, 3, 0, false, 0.0f);
	std::string Line;
	const char *pSource = "layout(location = 0) in vec2 aPos;";
	Compiler.ParseLine(Line, pSource, CGLSLCompiler::EShaderType::VERTEX);
	EXPECT_EQ(Line, pSource);
}

TEST(GLSLShaderCompiler, GlesVersionSpecificTransformations)
{
	CGLSLCompiler GLES2(2, 0, 0, true, 0.25f);
	std::string Line;
	GLES2.ParseLine(Line, "texture(tex, uv)", CGLSLCompiler::EShaderType::FRAGMENT);
	EXPECT_EQ(Line, "texture2D(tex, uv)");

	CGLSLCompiler GLES3(3, 0, 0, true, 0.25f);
	Line.clear();
	GLES3.ParseLine(Line, "noperspective centroid out vec2 vCoord;", CGLSLCompiler::EShaderType::VERTEX);
	EXPECT_EQ(Line, " out vec2 vCoord;");

	Line.clear();
	GLES3.ParseLine(Line, "texture(tex, uv);", CGLSLCompiler::EShaderType::FRAGMENT);
	EXPECT_EQ(Line, "texture(tex, uv, 0.250000);");
}