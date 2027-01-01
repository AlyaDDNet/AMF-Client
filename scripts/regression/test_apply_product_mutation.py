from pathlib import Path
import tempfile
import unittest

from apply_product_mutation import MutationError, apply


class ProductMutationPatchTest(unittest.TestCase):
	def test_drop_hook_targets_only_hook_press_handler(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/controls.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\tint *pVariable = pState->m_apVariables[g_Config.m_ClDummy];\n"
				"\tconst int Stroke = pResult->GetInteger(0);\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "drop-hook-press"), path)
			self.assertIn("pState->m_Input == INPUT_HOOK", path.read_text(encoding="utf-8"))

	def test_drop_hook_release_targets_release_branch(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/controls.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\tconst int Stroke = pResult->GetInteger(0);\n"
				"\tif(Stroke == 0 && *pVariable != 0 && pState->m_Input >= 0 &&\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "drop-hook-release"), path)
			self.assertIn("discard Hook release", path.read_text(encoding="utf-8"))

	def test_route_dummy_mutation_targets_input_state_selection(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/controls.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\tint *pVariable = pState->m_apVariables[g_Config.m_ClDummy];\n"
				"\tconst int Stroke = pResult->GetInteger(0);\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "route-dummy-input-to-main"), path)
			self.assertIn("m_apVariables[0]", path.read_text(encoding="utf-8"))

	def test_freeze_cursor_mutation_targets_routed_gameplay_input(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/controls.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\t\tTarget = ScaleMouseDistance(Target);\n"
				"\t\tm_aInputData[g_Config.m_ClDummy].m_TargetX = (int)Target.x;\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "freeze-cursor-x"), path)
			self.assertIn("m_TargetX = 1", path.read_text(encoding="utf-8"))

	def test_drop_metadata_targets_only_first_identity_send_loop(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/engine/client/client.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\tfor(const auto &InfoMessage : aInfoMessages)\n\t{\n\t\tCMsgPacker Msg(InfoMessage.m_MsgId, true);\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "drop-amf-identity"), path)
			self.assertIn("NETMSG_IAMBESTCLIENT", path.read_text(encoding="utf-8"))

	def test_metadata_order_mutation_reverses_only_metadata_iteration(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/engine/client/client.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\tconst auto aInfoMessages = AmfClientMetadata::BuildAmfClientInfoMessages(CLIENT_RELEASE_VERSION, __DATE__, __TIME__, ExeSize);\n"
				"\tfor(const auto &InfoMessage : aInfoMessages)\n\t{\n"
				"\t\tCMsgPacker Msg(InfoMessage.m_MsgId, true);\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "reverse-amf-metadata-order"), path)
			self.assertIn("aInfoMessages.rbegin()", path.read_text(encoding="utf-8"))

	def test_drop_input_targets_send_message_only(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/engine/client/client.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"int CClient::SendMsg(int Conn, CMsgPacker *pMsg, int Flags)\n{\n"
				"\tif(State() == IClient::STATE_OFFLINE)\n\t\treturn 0;\n}\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "drop-input-packets"), path)
			self.assertIn("pMsg->m_MsgId == NETMSG_INPUT", path.read_text(encoding="utf-8"))

	def test_zero_fast_prediction_mutation_targets_effective_offset(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/tclient/inputs.cpp"
			path.parent.mkdir(parents=True)
			path.write_text("\t\treturn g_Config.m_AmfFastInputAmount / 20.0f;\n", encoding="utf-8")
			self.assertEqual(apply(source, "zero-fast-prediction-offset"), path)
			self.assertIn("return 0.0f", path.read_text(encoding="utf-8"))

	def test_fast_rounding_mutation_targets_fractional_prediction_ticks(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/tclient/inputs.cpp"
			path.parent.mkdir(parents=True)
			path.write_text("\treturn (int)std::ceil(OffsetTicks);\n", encoding="utf-8")
			self.assertEqual(apply(source, "round-fast-offset-down"), path)
			self.assertIn("truncate fractional prediction ticks", path.read_text(encoding="utf-8"))

	def test_saiko_plus_mutation_targets_only_its_extra_local_tick(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/tclient/inputs.cpp"
			path.parent.mkdir(parents=True)
			path.write_text("\t\treturn (int)std::ceil(OffsetTicks + 1.0f);\n", encoding="utf-8")
			self.assertEqual(apply(source, "drop-saiko-plus-extra-tick"), path)
			self.assertIn("remove Saiko+ local tick", path.read_text(encoding="utf-8"))

	def test_clientver_parameter_mutation_offsets_only_client_version_string(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/engine/client/client.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"AmfClientMetadata::PackClientVersionMessage(MsgVer, m_ConnectionId, GameClient()->DDNetVersion(), GameClient()->DDNetVersionStr());",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "offset-clientver-string"), path)
			self.assertIn("DDNetVersionStr() + 1", path.read_text(encoding="utf-8"))

	def test_unknown_mutation_is_rejected(self):
		with tempfile.TemporaryDirectory() as directory:
			with self.assertRaises(MutationError):
				apply(Path(directory), "unknown")


if __name__ == "__main__":
	unittest.main()
