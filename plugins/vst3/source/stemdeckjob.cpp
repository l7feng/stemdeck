//-----------------------------------------------------------------------------
// StemDeck VST3 壳——任务桥实现。
//-----------------------------------------------------------------------------
#include "stemdeckjob.h"

#include "stemdecktext.h"
#include "stemdeckstrings.h"
#include "stemdecktracks.h"

#include <chrono>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>

namespace StemDeck {

namespace {

std::filesystem::path toFsPath (const std::string& utf8)
{
#if defined(_WIN32)
	// C++17 的 path(std::string) 按本机窄编码解释，UTF-8 路径要用 u8path。
	return std::filesystem::u8path (utf8);
#else
	return std::filesystem::path (utf8);
#endif
}

std::string joinKeys (const std::vector<std::string>& keys)
{
	std::string out;
	for (size_t i = 0; i < keys.size (); ++i)
	{
		if (i > 0)
			out += "、";
		out += keys[i];
	}
	return out;
}

std::vector<std::string> keysOfMask (uint32_t mask)
{
	std::vector<std::string> keys;
	for (size_t i = 0; i < kTrackCount; ++i)
	{
		if (mask & kTracks[i].mask)
			keys.emplace_back (kTracks[i].key);
	}
	return keys;
}

void applyJobSnapshot (const JsonValue& job, JobResult& result, const JobCallbacks& callbacks,
                       std::string& lastState)
{
	const std::string state = job.stringOr ("state");
	result.state = state;
	if (!state.empty () && state != lastState)
	{
		lastState = state;
		if (callbacks.onState)
			callbacks.onState (state);
	}

	if (const JsonValue* progress = job.find ("progress"))
	{
		if (callbacks.onProgress)
		{
			callbacks.onProgress (progress->numberOr ("percent", 0.0),
			                       progress->numberOr ("done", 0.0),
			                       progress->numberOr ("total", 0.0));
		}
	}

	result.outputs.clear ();
	if (const JsonValue* outputs = job.find ("outputs"))
	{
		if (outputs->isArray ())
		{
			for (const JsonValue& item : outputs->items ())
			{
				if (!item.isObject ())
					continue;
				JobOutput output;
				output.key = item.stringOr ("key");
				output.name = item.stringOr ("name");
				output.path = item.stringOr ("path");
				output.seconds = item.numberOr ("seconds", 0.0);
				output.peak = item.numberOr ("peak", 0.0);
				output.sha256 = item.stringOr ("sha256");
				result.outputs.push_back (std::move (output));
			}
		}
	}

	result.warnings.clear ();
	if (const JsonValue* warnings = job.find ("warnings"))
	{
		if (warnings->isArray ())
		{
			for (const JsonValue& item : warnings->items ())
			{
				if (item.isString () && !item.asString ().empty ())
					result.warnings.push_back (item.asString ());
			}
		}
	}

	result.note = job.stringOr ("note");

	result.errorCode.clear ();
	result.errorMessage.clear ();
	result.errorHint.clear ();
	if (const JsonValue* error = job.find ("error"))
	{
		if (error->isObject ())
		{
			result.errorCode = error->stringOr ("code");
			result.errorMessage = error->stringOr ("message");
			result.errorHint = error->stringOr ("hint");
		}
	}
}

struct CallbackRestore
{
	Client& client;
	Client::EventCallback previous;
	~CallbackRestore ()
	{
		client.setEventCallback (previous);
	}
};

bool buildJobRequestImpl (const State& state, const std::string& inputPath,
                          const std::string& outDir, JobRequest& out, std::string& error)
{
	out = JobRequest {};
	error.clear ();

	if (inputPath.empty ())
	{
		error = "没有输入音频：先让宿主把 ARA 片段音频准备好";
		return false;
	}
	if (!isValidUtf8 (inputPath))
	{
		error = "输入音频路径不是合法 UTF-8";
		return false;
	}
	std::error_code ec;
	if (!std::filesystem::is_regular_file (toFsPath (inputPath), ec) || ec)
	{
		error = "输入文件不存在：" + inputPath;
		return false;
	}

	const int32_t qualityIndex = clampIndex (state.quality, kQualityCount);
	if (qualityIndex != 0)
	{
		// 服务契约（proto.normalize_job）没有质量字段：发出去只会被静默忽略，
		// 用户会以为「精细」生效了。宁可显式报错。
		const UiText& text = uiText ();
		error = std::string ("质量档位「") + text.qualityValues[qualityIndex] +
		        "」目前没有可下发的参数（服务契约没有质量字段），请改回「" +
		        text.qualityValues[0] + "」；扩契约待人类裁决";
		return false;
	}

	const int32_t modelIndex = clampIndex (state.modelIndex, kModelCount);
	const ModelDef& model = kModels[modelIndex];

	const uint32_t wanted = state.tracksMask & kTracksAllMask & model.tracksMask;
	if (wanted == 0)
	{
		std::vector<std::string> names;
		for (size_t i = 0; i < kTrackCount; ++i)
		{
			if (model.tracksMask & kTracks[i].mask)
				names.emplace_back (uiText ().trackValues[i]);
		}
		error = std::string ("当前引擎 ") + model.title + " 没有被选中的轨道：它能出 " +
		        joinKeys (names) + "，请至少勾一个";
		return false;
	}

	out.inputPath = inputPath;
	out.outDir = outDir;
	out.engine = model.key;
	out.modelId = model.defaultModelId;
	out.tracks = keysOfMask (wanted);
	out.device = kDevices[clampIndex (state.device, kDeviceCount)].key;
	out.overwrite = state.overwrite;
	out.client = "vst3";
	return true;
}

} // namespace

//------------------------------------------------------------------------
bool buildJobRequest (const State& state, const std::string& inputPath, JobRequest& out,
                      std::string& error)
{
	return buildJobRequestImpl (state, inputPath, state.outputDir, out, error);
}

//------------------------------------------------------------------------
bool buildAraJobRequest (const State& state, const std::string& clipWavPath,
                         const std::string& outDir, JobRequest& out, std::string& error)
{
	out = JobRequest {};
	error.clear ();

	if (outDir.empty ())
	{
		error = "临时输出目录为空";
		return false;
	}
	if (!isValidUtf8 (outDir))
	{
		error = "临时输出目录不是合法 UTF-8";
		return false;
	}
	return buildJobRequestImpl (state, clipWavPath, outDir, out, error);
}

//------------------------------------------------------------------------
bool verifyModelTable (const JsonValue& modelsResult, std::string& error)
{
	error.clear ();
	const JsonValue* models = modelsResult.find ("models");
	if (!models || !models->isArray ())
	{
		error = "服务的 models 应答里没有 models 数组，无法核对引擎与轨道";
		return false;
	}

	for (size_t i = 0; i < kModelCount; ++i)
	{
		const ModelDef& model = kModels[i];
		const JsonValue* row = nullptr;
		for (const JsonValue& item : models->items ())
		{
			if (item.isObject () && item.stringOr ("engine") == model.key)
			{
				row = &item;
				break;
			}
		}
		if (!row)
		{
			error = std::string ("服务没有登记引擎 ") + model.key +
			        "（models.json 里没有它），无法提交；用 `stemdeck list` 看已登记的模型";
			return false;
		}

		const std::string serviceId = row->stringOr ("id");
		if (serviceId != model.defaultModelId)
		{
			error = std::string ("引擎 ") + model.key + " 在服务里的默认模型是 " + serviceId +
			        "，插件表里是 " + model.defaultModelId + "；两边不一致，拒绝提交";
			return false;
		}

		std::set<std::string> serviceKeys;
		if (const JsonValue* keys = row->find ("keys"))
		{
			if (keys->isArray ())
			{
				for (const JsonValue& key : keys->items ())
				{
					if (key.isString ())
						serviceKeys.insert (key.asString ());
				}
			}
		}
		const std::vector<std::string> ours = keysOfMask (model.tracksMask);
		const std::set<std::string> ourKeys (ours.begin (), ours.end ());
		if (serviceKeys != ourKeys)
		{
			std::vector<std::string> serviceList (serviceKeys.begin (), serviceKeys.end ());
			error = std::string ("引擎 ") + model.key + " 的轨道两边不一致：服务有 " +
			        joinKeys (serviceList) + "，插件表有 " + joinKeys (ours) + "；拒绝提交";
			return false;
		}
	}
	return true;
}

//------------------------------------------------------------------------
JobResult runJob (Client& client, const JobRequest& request, const std::atomic<bool>& cancelFlag,
                  const JobCallbacks& callbacks, double pollSeconds, double maxSeconds)
{
	JobResult result;
	const auto startedAt = std::chrono::steady_clock::now ();

	std::string jobId; // 提交之后才知道；事件在提交前到达的一律不认
	const CallbackRestore restore {client, client.eventCallback ()};
	client.setEventCallback ([&] (const std::string& event, const std::string& id,
	                              const JsonValue& data) {
		if (!jobId.empty () && id != jobId)
			return; // 服务是广播给所有会话的，别把别人的任务当成自己的
		if (event == "progress")
		{
			if (callbacks.onProgress)
				callbacks.onProgress (data.numberOr ("percent", 0.0), data.numberOr ("done", 0.0),
				                      data.numberOr ("total", 0.0));
		}
		else if (event == "state")
		{
			if (callbacks.onState)
				callbacks.onState (data.stringOr ("state"));
		}
		else if (event == "warning")
		{
			if (callbacks.onWarning)
				callbacks.onWarning (data.stringOr ("message"));
		}
		else if (event == "stage")
		{
			if (callbacks.onNote)
				callbacks.onNote ("阶段：" + data.stringOr ("stage"));
		}
	});

	auto localError = [&result] (const std::string& code, const std::string& message,
	                             const std::string& hint) {
		result.outcome = JobOutcome::LocalError;
		result.errorCode = code;
		result.errorMessage = message;
		result.errorHint = hint;
	};

	try
	{
		//---1) 先用服务的 models 应答复核静态表：宁可报错，也不按其中一边静默提交---
		std::string tableError;
		if (!verifyModelTable (client.models (), tableError))
		{
			localError ("model_table_mismatch", tableError, {});
		}
		else
		{
			//---2) 提交---
			JsonValue params = JsonValue::makeObject ();
			params.set ("input", JsonValue::makeString (request.inputPath));
			if (!request.outDir.empty ())
				params.set ("out_dir", JsonValue::makeString (request.outDir));
			if (!request.modelId.empty ())
				params.set ("model_id", JsonValue::makeString (request.modelId));
			params.set ("engine", JsonValue::makeString (request.engine));
			JsonValue tracks = JsonValue::makeArray ();
			for (const std::string& key : request.tracks)
				tracks.push (JsonValue::makeString (key));
			params.set ("tracks", tracks);
			params.set ("device", JsonValue::makeString (request.device));
			params.set ("overwrite", JsonValue::makeBool (request.overwrite));
			params.set ("client", JsonValue::makeString (request.client));
			if (!request.projectId.empty ())
				params.set ("project_id", JsonValue::makeString (request.projectId));
			if (!request.label.empty ())
				params.set ("label", JsonValue::makeString (request.label));

			const JsonValue submitted = client.submit (params);
			jobId = submitted.stringOr ("job_id");
			result.jobId = jobId;
			if (jobId.empty ())
			{
				localError ("bad_response", "提交应答里没有 job_id，无法跟踪任务", {});
			}
			else
			{
				if (callbacks.onState)
					callbacks.onState (submitted.stringOr ("state", "queued"));

				//---3) 轮询到终态（服务端 wait 不阻塞连接，超时回 pending）---
				std::string lastState;
				bool cancelSent = false;
				bool terminal = false;
				while (!terminal)
				{
					if (cancelFlag.load () && !cancelSent)
					{
						cancelSent = true;
						if (callbacks.onNote)
							callbacks.onNote ("已请求取消");
						try
						{
							client.cancel (jobId);
						}
						catch (const ClientError&)
						{
							// 取消请求本身失败也要继续等终态：任务可能已经在跑完的路上，
							// 真实结果以服务端终态为准，不能自己猜。
						}
					}

					const JsonValue waited = client.wait (jobId, pollSeconds);
					const JsonValue* job = waited.find ("job");
					if (!job || !job->isObject ())
					{
						localError ("bad_response", "等待应答里没有 job 对象", {});
						break;
					}
					applyJobSnapshot (*job, result, callbacks, lastState);
					if (!waited.boolOr ("pending", false))
						terminal = true;

					const double elapsed =
					    std::chrono::duration<double> (std::chrono::steady_clock::now () - startedAt)
					        .count ();
					if (!terminal && elapsed > maxSeconds)
					{
						localError ("timeout",
						            "等待任务超过上限（" +
						                std::to_string (static_cast<long long> (maxSeconds)) +
						                " s），任务可能还在跑；确认服务状态后重新提交",
						            "用 `python -m stemdeck.cli status` 看任务状态");
						break;
					}
				}

				//---4) 终态归类---
				if (terminal)
				{
					if (result.state == "done")
						result.outcome = JobOutcome::Done;
					else if (result.state == "failed")
						result.outcome = JobOutcome::Failed;
					else if (result.state == "cancelled")
						result.outcome = JobOutcome::Cancelled;
					else
					{
						localError ("bad_response",
						            "服务没有给出终态（最后状态：" + result.state + "）", {});
					}
				}
			}
		}
	}
	catch (const ClientError& error)
	{
		localError (error.code (), error.message (), error.hint ());
	}

	// 客户端收到的 warning 事件原文也并进结果：服务端 job.warnings 是权威，
	// 但连接级 warning（例如握手后立刻报的设备偏差）只会走事件。
	for (const std::string& warning : client.warnings ())
	{
		bool known = false;
		for (const std::string& existing : result.warnings)
		{
			if (existing == warning)
			{
				known = true;
				break;
			}
		}
		if (!known)
			result.warnings.push_back (warning);
	}

	result.elapsedSeconds =
	    std::chrono::duration<double> (std::chrono::steady_clock::now () - startedAt).count ();
	return result;
}

//------------------------------------------------------------------------
std::string describeResult (const JobResult& result)
{
	std::string text;
	switch (result.outcome)
	{
		case JobOutcome::Done:
		{
			std::vector<std::string> names;
			for (const JobOutput& output : result.outputs)
				names.push_back (output.key.empty () ? output.name : output.key);
			text = "完成：" + std::to_string (result.outputs.size ()) + " 个文件";
			if (!names.empty ())
				text += "（" + joinKeys (names) + "）";
			break;
		}
		case JobOutcome::Failed:
			text = "失败［" + result.errorCode + "］：" + result.errorMessage;
			break;
		case JobOutcome::Cancelled:
			text = "已取消";
			if (!result.note.empty ())
				text += "（" + result.note + "）";
			break;
		case JobOutcome::LocalError:
			text = "未完成［" + result.errorCode + "］：" + result.errorMessage;
			break;
	}
	if (!result.errorHint.empty ())
		text += "｜" + result.errorHint;
	if (!result.warnings.empty ())
		text += "｜警告：" + result.warnings.front ();
	return text;
}

} // namespace StemDeck
