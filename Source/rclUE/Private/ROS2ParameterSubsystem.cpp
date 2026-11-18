#include "ROS2NodeSubsystem.h"
#include "Engine/GameInstance.h"
#include "Misc/ConfigCacheIni.h"

#include "Async/Async.h"
#include <type_traits>

#include <rosidl_runtime_c/string_functions.h>

#include "ROS2ParameterSubsystem.h"

DEFINE_LOG_CATEGORY(LogROS2ParameterSubsystem);

void on_describe_parameters(const void* request_msg, void* response_msg, void* context)
{
  const auto* req  = static_cast<const rcl_interfaces__srv__DescribeParameters_Request*>(request_msg);
  auto*       res  = static_cast<rcl_interfaces__srv__DescribeParameters_Response*>(response_msg);
  auto*       self = static_cast<UROS2ParameterSubsystem*>(context);

  const size_t count = req->names.size;

  // Grow the descriptor sequence if this request has more names than the pre-allocated capacity.
  if (res->descriptors.capacity < count)
  {
    rcl_interfaces__msg__ParameterDescriptor__Sequence__fini(&res->descriptors);
    rcl_interfaces__msg__ParameterDescriptor__Sequence__init(&res->descriptors, count);
  }
  res->descriptors.size = count;

  FScopeLock Lock(&self->Mutex);

  for (size_t i = 0; i < count; ++i)
  {
    const char*                            NameRaw = req->names.data[i].data;
    FString                                ParamName = StringCast<TCHAR>(NameRaw).Get();
    rcl_interfaces__msg__ParameterDescriptor& Desc = res->descriptors.data[i];

    rosidl_runtime_c__String__assign(&Desc.name, NameRaw);

    const FROS2Parameter* Cached = self->ParametersCache.Find(ParamName);
    if (Cached)
    {
      Desc.type = (uint8_t)ParameterType_LUT[Cached->Type];
      rosidl_runtime_c__String__assign(&Desc.description,
                                       StringCast<ANSICHAR>(*Cached->Description).Get());
      rosidl_runtime_c__String__assign(&Desc.additional_constraints,
                                       StringCast<ANSICHAR>(*Cached->AdditionalConstraints).Get());
      Desc.read_only      = Cached->ReadOnly;
      Desc.dynamic_typing = false;
    }
    else
    {
      Desc.type = 0;  // PARAMETER_NOT_SET
      rosidl_runtime_c__String__assign(&Desc.description, "");
      rosidl_runtime_c__String__assign(&Desc.additional_constraints, "");
      Desc.read_only      = false;
      Desc.dynamic_typing = false;
    }
  }

  UE_LOG(LogROS2ParameterSubsystem, Verbose, TEXT("describe_parameters: described %zu parameter(s)"), count);
}

void on_set_parameters_atomically(const void* request_msg, void* response_msg, void* context)
{
  const auto* req = static_cast<const rcl_interfaces__srv__SetParametersAtomically_Request*>(request_msg);
  auto*       res = static_cast<rcl_interfaces__srv__SetParametersAtomically_Response*>(response_msg);
  auto*       self = static_cast<UROS2ParameterSubsystem*>(context);

  res->result.successful = true;
  rosidl_runtime_c__String__assign(&res->result.reason, "");

  FScopeLock Lock(&self->Mutex);

  for (size_t i = 0; i < req->parameters.size; ++i)
  {
    const rcl_interfaces__msg__Parameter& p = req->parameters.data[i];
    const char*                           name = p.name.data;
    rcl_ret_t                             ret = RCL_RET_OK;

    switch (p.value.type)
    {
      case RCLC_PARAMETER_BOOL:
        ret = rclc_parameter_set_bool(&self->param_server, name, p.value.bool_value);
        break;
      case RCLC_PARAMETER_INT:
        ret = rclc_parameter_set_int(&self->param_server, name, p.value.integer_value);
        break;
      case RCLC_PARAMETER_DOUBLE:
        ret = rclc_parameter_set_double(&self->param_server, name, p.value.double_value);
        break;
      default:
        UE_LOG(LogROS2ParameterSubsystem, Warning, TEXT("set_parameters_atomically: unsupported type for '%s'"),
               StringCast<TCHAR>(name).Get());
        res->result.successful = false;
        rosidl_runtime_c__String__assign(&res->result.reason, "Unsupported parameter type");
        return;
    }

    if (ret != RCL_RET_OK)
    {
      UE_LOG(LogROS2ParameterSubsystem, Warning, TEXT("set_parameters_atomically: failed to set '%s' (ret=%d)"),
             StringCast<TCHAR>(name).Get(), (int)ret);
      res->result.successful = false;
      rosidl_runtime_c__String__assign(&res->result.reason, "Failed to set parameter");
      return;
    }
  }

  UE_LOG(LogROS2ParameterSubsystem, Verbose, TEXT("set_parameters_atomically: set %zu parameter(s) successfully"),
         req->parameters.size);
}

bool on_parameter_changed(const Parameter* old_param, const Parameter* new_param, void* context)
{
  UROS2ParameterSubsystem* ParamSubsystem = static_cast<UROS2ParameterSubsystem*>(context);

  if (old_param == nullptr && new_param == nullptr)
  {
    UE_LOG(LogROS2ParameterSubsystem, Error, TEXT("Callback error, both parameters are nullptr"));
    return false;
  }

  const TWeakObjectPtr<UROS2ParameterSubsystem> ParamSubsystemWeakPtr(ParamSubsystem);

  if (new_param != nullptr)
  {
    FString NewParamName = StringCast<TCHAR>(old_param->name.data).Get();
    UE_LOG(LogROS2ParameterSubsystem, Verbose, TEXT("Parameter '%s' modified"), *NewParamName);
    const FROS2Parameter* UpdatedParamPtr = ParamSubsystem->UpdateParameterInternal(*new_param);

    const FROS2Parameter UpdatedParamValue = *UpdatedParamPtr;
    const bool           bIsCreate = (old_param == nullptr);

    AsyncTask(ENamedThreads::GameThread, [ParamSubsystemWeakPtr, UpdatedParamValue, bIsCreate, NewParamName]() {
      if (!ParamSubsystemWeakPtr.IsValid())
      {
        return;
      }

      auto* Subsystem = ParamSubsystemWeakPtr.Get();
      if (bIsCreate)
      {
        UE_LOG(LogROS2ParameterSubsystem, Display, TEXT("Creating parameter '%s'"), *NewParamName);
        Subsystem->OnParameterAdded.Broadcast(UpdatedParamValue);
      }

      Subsystem->OnParameterChanged.Broadcast(UpdatedParamValue);
    });
  }
  else
  {
    FString ParamName = StringCast<TCHAR>(old_param->name.data).Get();
    UE_LOG(LogROS2ParameterSubsystem, Display, TEXT("Deleting parameter '%s'"), *ParamName);

    AsyncTask(ENamedThreads::GameThread, [ParamSubsystemWeakPtr, ParamName]() {
      if (!ParamSubsystemWeakPtr.IsValid())
      {
        return;
      }
      ParamSubsystemWeakPtr->OnParameterDeleted.Broadcast(ParamName);
    });
  }

  return true;
}

bool UROS2ParameterSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
  return true;
}

void UROS2ParameterSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
  Collection.InitializeDependency<UROS2NodeSubsystem>();
  Super::Initialize(Collection);

  UROS2NodeSubsystem* NodeSubsystem = GetGameInstance()->GetSubsystem<UROS2NodeSubsystem>();
  UROS2Subsystem*     R2Subsystem   = GetGameInstance()->GetSubsystem<UROS2Subsystem>();

  // If ParameterNodeNamespace is set in DefaultGame.ini ([/Script/rclUE]), create a dedicated
  // node for the parameter server so its service paths are namespaced independently of the
  // shared subscriber node (which keeps its own name/namespace for topic subscriptions).
  rcl_node_t* ParamNodePtr = NodeSubsystem->GetRCLNode();

  static const TCHAR* Section = TEXT("/Script/rclUE");
  FString ParameterNodeNamespace;
  GConfig->GetString(Section, TEXT("ParameterNodeNamespace"), ParameterNodeNamespace, GGameIni);
  ParameterNodeNamespace = ParameterNodeNamespace.TrimStartAndEnd();

  if (!ParameterNodeNamespace.IsEmpty())
  {
    _param_rcl_node        = rcl_get_zero_initialized_node();
    rcl_node_options_t ops = rcl_node_get_default_options();
    ops.allocator          = R2Subsystem->Allocator();
    rcl_ret_t ret = rclc_node_init_with_options(
      &_param_rcl_node,
      StringCast<ANSICHAR>(*NodeSubsystem->Name).Get(),
      StringCast<ANSICHAR>(*ParameterNodeNamespace).Get(),
      &R2Subsystem->GetSupport()->Get(),
      &ops);
    if (ret == RCL_RET_OK)
    {
      bHasSeparateParamNode = true;
      ParamNodePtr          = &_param_rcl_node;
      UE_LOG(LogROS2ParameterSubsystem, Display,
             TEXT("Created dedicated parameter node '/%s/%s' for parameter server"),
             *ParameterNodeNamespace, *NodeSubsystem->Name);
    }
    else
    {
      UE_LOG(LogROS2ParameterSubsystem, Error,
             TEXT("Failed to create dedicated parameter node — falling back to shared node"));
    }
  }

  int32 ParameterServerMaxParameters = 64;
  GConfig->GetInt(Section, TEXT("ParameterServerMaxParameters"), ParameterServerMaxParameters, GGameIni);
  ParameterServerMaxParameters = FMath::Max(1, ParameterServerMaxParameters);

  rclc_parameter_options_t ParameterOptions;
  ParameterOptions.notify_changed_over_dds = true;
  ParameterOptions.max_params = static_cast<size_t>(ParameterServerMaxParameters);
  ParameterOptions.allow_undeclared_parameters = false;
  ParameterOptions.low_mem_mode = false;

  rcl_ret_t ParameterServerRet =
    rclc_parameter_server_init_with_option(&param_server, ParamNodePtr, &ParameterOptions);
  if (ParameterServerRet != RCL_RET_OK)
  {
    UE_LOG(LogROS2ParameterSubsystem, Error,
           TEXT("Failed to initialise parameter server with capacity %d (ret=%d)"),
           ParameterServerMaxParameters, (int)ParameterServerRet);
    return;
  }

  rclc_executor_init(&executor, &R2Subsystem->GetSupport()->Get().context, RCLC_EXECUTOR_PARAMETER_SERVER_HANDLES + 1,
                     R2Subsystem->AllocatorPtr());
  rclc_executor_add_parameter_server_with_context(&executor, &param_server, on_parameter_changed, this);

  // rclc_parameter (Kilted, RCLC_EXECUTOR_PARAMETER_SERVER_HANDLES == 6) registers
  // set_parameters_atomically as a stub that returns "Unimplemented service".
  // Replace that stub's callback in-place so requests are handled by our implementation.
  rcl_interfaces__srv__SetParametersAtomically_Request__init(&set_atomically_req);
  rcl_interfaces__srv__SetParametersAtomically_Response__init(&set_atomically_res);

  bool bFoundStub = false;
  for (size_t i = 0; i < executor.index; ++i)
  {
    rclc_executor_handle_t& Handle = executor.handles[i];
    if (Handle.type != RCLC_SERVICE_WITH_CONTEXT || Handle.service == nullptr)
    {
      continue;
    }
    const char* SvcName = rcl_service_get_service_name(Handle.service);
    if (SvcName && FString(SvcName).EndsWith(TEXT("set_parameters_atomically")))
    {
      Handle.service_callback_with_context = on_set_parameters_atomically;
      Handle.callback_context              = this;
      Handle.data                          = &set_atomically_req;
      Handle.data_response_msg             = &set_atomically_res;
      bFoundStub                           = true;
      UE_LOG(LogROS2ParameterSubsystem, Display,
             TEXT("Replaced set_parameters_atomically stub callback on '%s'"), *NodeSubsystem->Name);
      break;
    }
  }

  if (!bFoundStub)
  {
    UE_LOG(LogROS2ParameterSubsystem, Warning,
           TEXT("set_parameters_atomically stub not found in executor handles — service will remain unimplemented"));
  }

  // Replace describe_parameters callback — rclc_parameter stores descriptor strings in buffers with
  // a hard capacity limit, truncating long additional_constraints values to empty. Reading from
  // ParametersCache directly removes that limit.
  rcl_interfaces__srv__DescribeParameters_Request__init(&describe_req);
  rcl_interfaces__srv__DescribeParameters_Response__init(&describe_res);
  rcl_interfaces__msg__ParameterDescriptor__Sequence__init(&describe_res.descriptors, 32);
  describe_res.descriptors.size = 0;

  bool bFoundDescribe = false;
  for (size_t i = 0; i < executor.index; ++i)
  {
    rclc_executor_handle_t& Handle = executor.handles[i];
    if (Handle.type != RCLC_SERVICE_WITH_CONTEXT || Handle.service == nullptr)
    {
      continue;
    }
    const char* SvcName = rcl_service_get_service_name(Handle.service);
    if (SvcName && FString(SvcName).EndsWith(TEXT("describe_parameters")))
    {
      Handle.service_callback_with_context = on_describe_parameters;
      Handle.callback_context              = this;
      Handle.data                          = &describe_req;
      Handle.data_response_msg             = &describe_res;
      bFoundDescribe                       = true;
      UE_LOG(LogROS2ParameterSubsystem, Display,
             TEXT("Replaced describe_parameters callback to support long additional_constraints on '%s'"),
             *NodeSubsystem->Name);
      break;
    }
  }

  if (!bFoundDescribe)
  {
    UE_LOG(LogROS2ParameterSubsystem, Warning,
           TEXT("describe_parameters handle not found — additional_constraints may be truncated"));
  }

  bIsInitialized = true;
  UE_LOG(LogROS2ParameterSubsystem, Display, TEXT("Initialised parameter server on node '%s'"), *NodeSubsystem->Name);
}

void UROS2ParameterSubsystem::Deinitialize()
{
  FScopeLock Lock(&Mutex);

  bIsInitialized = false;

  UROS2NodeSubsystem* NodeSubsystem = GetGameInstance()->GetSubsystem<UROS2NodeSubsystem>();
  bool                bNodeValid = IsValid(NodeSubsystem) && NodeSubsystem->State == UROS2State::Initialized;

  // rclc_executor_fini destroys its internal wait set via the RMW layer,
  // which requires a valid RCL context. Only safe to call if the node
  // (and therefore the context) is still alive.
  if (bNodeValid)
  {
    rclc_executor_fini(&executor);
    rcl_interfaces__srv__SetParametersAtomically_Request__fini(&set_atomically_req);
    rcl_interfaces__srv__SetParametersAtomically_Response__fini(&set_atomically_res);
    rcl_interfaces__srv__DescribeParameters_Request__fini(&describe_req);
    rcl_interfaces__srv__DescribeParameters_Response__fini(&describe_res);

    rcl_node_t* ParamNodePtr = bHasSeparateParamNode ? &_param_rcl_node : NodeSubsystem->GetRCLNode();
    rclc_parameter_server_fini(&param_server, ParamNodePtr);

    if (bHasSeparateParamNode)
    {
      RCSOFTCHECK(rcl_node_fini(&_param_rcl_node));
      bHasSeparateParamNode = false;
    }

    UE_LOG(LogROS2ParameterSubsystem, Display, TEXT("Destroyed parameter server on node '%s'"), *NodeSubsystem->Name);
  }
  else
  {
    UE_LOG(LogROS2ParameterSubsystem, Warning, TEXT("Skipping parameter subsystem fini - node already destroyed"));
  }

  Super::Deinitialize();
}

void UROS2ParameterSubsystem::AddParameter(const FROS2Parameter& Parameter)
{
  FScopeLock Lock(&Mutex);

  const auto* ParameterType = ParameterType_LUT.Find(Parameter.Type);
  if (ParameterType == nullptr)
  {
    UE_LOG(LogROS2ParameterSubsystem, Error, TEXT("Unsupported param type for '%s'"), *Parameter.Name);
    return;
  }

  const auto ParameterName = StringCast<ANSICHAR>(*Parameter.Name);
  rcl_ret_t  Ret = rclc_add_parameter(&param_server, ParameterName.Get(), *ParameterType);
  if (Ret != RCL_RET_OK)
  {
    UE_LOG(LogROS2ParameterSubsystem, Error,
           TEXT("Failed to add parameter '%s' to rclc parameter server (ret=%d)"), *Parameter.Name, (int)Ret);
    return;
  }

  ParametersCache.Add(Parameter.Name, Parameter);

  Ret = rclc_add_parameter_description(&param_server, ParameterName.Get(),
                                       StringCast<ANSICHAR>(*Parameter.Description).Get(),
                                       StringCast<ANSICHAR>(*Parameter.AdditionalConstraints).Get());
  if (Ret != RCL_RET_OK)
  {
    UE_LOG(LogROS2ParameterSubsystem, Warning,
           TEXT("Failed to add description for parameter '%s' (ret=%d)"), *Parameter.Name, (int)Ret);
  }

  Ret = rclc_set_parameter_read_only(&param_server, ParameterName.Get(), Parameter.ReadOnly);
  if (Ret != RCL_RET_OK)
  {
    UE_LOG(LogROS2ParameterSubsystem, Warning,
           TEXT("Failed to set read-only flag for parameter '%s' (ret=%d)"), *Parameter.Name, (int)Ret);
  }
  UE_LOG(LogROS2ParameterSubsystem, Display, TEXT("Added parameter '%s'"), *Parameter.Name);

  // Each rclc set publishes a "changed" event. A starting value is not a change.
  // parameter_persistence would otherwise save each default. rclc_add_parameter
  // already published the "new" event. The local change callback still fires.
  const bool bNotify = param_server.notify_changed_over_dds;
  param_server.notify_changed_over_dds = false;
  UpdateParameter(Parameter);
  param_server.notify_changed_over_dds = bNotify;
}

void UROS2ParameterSubsystem::DeleteParameter(const FROS2Parameter& Parameter)
{
  DeleteParameterByName(Parameter.Name);
}

void UROS2ParameterSubsystem::DeleteParameterByName(const FString& ParameterName)
{
  FScopeLock Lock(&Mutex);
  rclc_delete_parameter(&param_server, StringCast<ANSICHAR>(*ParameterName).Get());
  ParametersCache.Remove(ParameterName);
}

void UROS2ParameterSubsystem::UpdateParameter(const FROS2Parameter& Param)
{
  FScopeLock Lock(&Mutex);
  switch (Param.Type)
  {
    case UParameterType::Boolean:
      rclc_parameter_set_bool(&param_server, StringCast<ANSICHAR>(*Param.Name).Get(), Param.Value.Get<bool>());
      break;
    case UParameterType::Integer:
      rclc_parameter_set_int(&param_server, StringCast<ANSICHAR>(*Param.Name).Get(), Param.Value.Get<int64>());
      break;
    case UParameterType::Double:
      rclc_parameter_set_double(&param_server, StringCast<ANSICHAR>(*Param.Name).Get(), Param.Value.Get<double>());
      break;
    default:
      UE_LOG(LogROS2ParameterSubsystem, Error, TEXT("Unsupported param type in update of '%s'"), *Param.Name);
      return;
  }
}

FROS2Parameter* UROS2ParameterSubsystem::UpdateParameterInternal(const Parameter& NewParam)
{
  FScopeLock Lock(&Mutex);
  FString    ParamName = StringCast<TCHAR>(NewParam.name.data).Get();
  if (ParametersCache.Contains(ParamName))
  {
    auto CachedParamPtr = ParametersCache.Find(ParamName);

    FROS2Parameter& CachedParam = *CachedParamPtr;
    switch (NewParam.value.type)
    {
      case RCLC_PARAMETER_BOOL:
        CachedParam.Type = UParameterType::Boolean;
        CachedParam.Value.Set<bool>(NewParam.value.bool_value);
        break;
      case RCLC_PARAMETER_INT:
        CachedParam.Type = UParameterType::Integer;
        CachedParam.Value.Set<int64>(NewParam.value.integer_value);
        break;
      case RCLC_PARAMETER_DOUBLE:
        CachedParam.Type = UParameterType::Double;
        CachedParam.Value.Set<double>(NewParam.value.double_value);
        break;
      default:
        UE_LOG(LogROS2ParameterSubsystem, Error, TEXT("Unsupported param type in update of '%s'"), *ParamName);
        return nullptr;
    }

    return CachedParamPtr;
  }
  UE_LOG(LogROS2ParameterSubsystem, Error, TEXT("Param '%s' not found"), *ParamName);
  return nullptr;
}

void UROS2ParameterSubsystem::Tick(float DeltaTime)
{
  if (!bIsInitialized)
  {
    return;
  }
  rclc_executor_spin_some(&executor, 0);
}

bool UROS2ParameterSubsystem::IsTickable() const
{
  return true;
}

bool UROS2ParameterSubsystem::IsTickableWhenPaused() const
{
  return false;
}

bool UROS2ParameterSubsystem::IsTickableInEditor() const
{
  return false;
}

TStatId UROS2ParameterSubsystem::GetStatId() const
{
  RETURN_QUICK_DECLARE_CYCLE_STAT(UROS2ParameterSubsystem, STATGROUP_Tickables);
}

FROS2Parameter UROS2ParameterSubsystem::GetParameterByName(const FString& Name)
{
  auto Param = ParametersCache.Find(Name);

  if (Param != nullptr)
  {
    return *Param;
  }
  return FROS2Parameter();
}

bool UROS2ParameterBlueprintLibrary::GetBooleanParameter(const FROS2Parameter& Param)
{
  if (Param.Value.IsType<bool>())
  {
    return Param.Value.Get<bool>();
  }
  return false;
}

int64 UROS2ParameterBlueprintLibrary::GetIntegerParameter(const FROS2Parameter& Param)
{
  if (Param.Value.IsType<int64>())
  {
    return Param.Value.Get<int64>();
  }
  return 0;
}

double UROS2ParameterBlueprintLibrary::GetDoubleParameter(const FROS2Parameter& Param)
{
  if (Param.Value.IsType<double>())
  {
    return Param.Value.Get<double>();
  }
  return 0.0;
}

FROS2Parameter& UROS2ParameterBlueprintLibrary::SetBooleanParameter(FROS2Parameter& Param, bool InValue)
{
  Param.Type = UParameterType::Boolean;
  Param.Value.Set<bool>(InValue);
  return Param;
}

FROS2Parameter& UROS2ParameterBlueprintLibrary::SetIntegerParameter(FROS2Parameter& Param, int64 InValue)
{
  Param.Type = UParameterType::Integer;
  Param.Value.Set<int64>(InValue);
  return Param;
}

FROS2Parameter& UROS2ParameterBlueprintLibrary::SetDoubleParameter(FROS2Parameter& Param, double InValue)
{
  Param.Type = UParameterType::Double;
  Param.Value.Set<double>(InValue);
  return Param;
}
