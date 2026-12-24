// SPDX-License-Identifier: GPL-2.0-only
// Include inside events.cpp's anonymous namespace after tryConsume().
// The queue owns waiter records. The waiting call keeps a stable snapshot
// of the guest handle array until its record has been removed.
constexpr U maxWaitHandles=64;

// The caller holds gate and offers one signal before storing it in the
// affected object. For WaitAll this signal is the final required member.
// Check every other object first so a partial set consumes nothing.
bool releaseWaiter(Waiter& w,U handle,U status){
    if(w.status!=pending)return false;
    auto claim=[&](U index){
        if(status!=success)return status;
        auto& event=events.at(handle);
        if(!event.mutant)return index;
        const bool abandoned=event.abandoned;
        tryConsume(event,true,w.pcr);
        return (abandoned?0x80u:0u)+index;
    };
    if(!w.count){
        if(w.handle!=handle)return false;
        w.status=claim(0);
        return true;
    }
    U index=0;
    while(index<w.count && w.handles[index]!=handle)++index;
    if(index==w.count)return false;
    if(status!=success){
        w.status=status; // close cancels any pending group containing it
        return true;
    }
    if(w.any){
        w.status=claim(index);
        return true;
    }
    std::array<Event*,maxWaitHandles> others;
    U count=0;
    for(U i=0;i<w.count;++i){
        if(i==index)continue;
        const auto it=events.find(w.handles[i]);
        if(it==events.end() || !tryConsume(it->second,false,w.pcr))return false;
        others[count++]=&it->second;
    }
    w.status=claim(0);
    for(U i=0;i<count;++i){
        if(others[i]->abandoned)w.status=0x80;
        tryConsume(*others[i],true,w.pcr);
    }
    return true;
}

U waitForHandles(PPCContext& ctx,B* base,bool winsock=false){
    std::unique_lock lock(gate);
    const U count=ctx.r3.u32,address=ctx.r4.u32,type=ctx.r5.u32;
    const U mode=ctx.r6.u32,alertable=ctx.r7.u32,timeoutPtr=ctx.r8.u32;
    if(!ready(base) || !count || count>maxWaitHandles || (address&3) ||
       type>1 || mode>1)return bad_parameter;
    const auto* entries=memory->Translate(address,count*4);
    if(!entries)return bad_parameter;
    refreshTimers();
    std::array<U,maxWaitHandles> handles;
    U first=count,available=0,pcr=ctx.r13.u32;
    bool abandoned=false;
    for(U i=0;i<count;++i){
        const U h=handles[i]=read<U>(entries+4*i);
        for(U j=0;j<i;++j)if(handles[j]==h)return bad_parameter;
        const auto it=events.find(h);
        // ReXGlue reports invalid parameter for a bad *member* at entry.
        // Closing a valid member after this wait parks returns bad_handle.
        if(it==events.end())return bad_parameter;
        if(tryConsume(it->second,false,pcr)){
            abandoned|=it->second.abandoned;
            ++available;
            if(first==count)first=i;
        }
    }
    if(alertable)return unsupported; // no guest APC delivery
    T ticks=0;
    if(winsock){
        // Unlike NtWait..., the Winsock wrapper takes milliseconds by value.
        if(timeoutPtr!=0xffffffffu)ticks=0-T(timeoutPtr)*10'000;
    }else if(timeoutPtr){
        const auto* p=memory->Translate(timeoutPtr,8);
        if(!p)return bad_parameter;
        ticks=read<T>(p);
    }
    const bool any=type==1;
    if(any && available){
        auto& e=events.find(handles[first])->second;
        U result=(e.abandoned?0x80u:0u)+first;
        tryConsume(e,true,pcr);
        return result;
    }
    if(!any && available==count){
        for(U i=0;i<count;++i)tryConsume(events.find(handles[i])->second,true,pcr);
        return abandoned?0x80:success;
    }

    const bool timed=winsock?timeoutPtr!=0xffffffffu:timeoutPtr!=0;
    if(!timed && !workerHooks.waitHandle)return unsupported;
    if(ticks>>63)ticks=0-ticks;
    else if(ticks){
        const auto now=fileTime();
        if(!now)return failed;
        ticks=ticks>now?ticks-now:0;
    }
    if(timed && !ticks)return timeout;
    if(ticks>max_wait_ticks)return unsupported;
    const T start=nowNs(),budget=timed?ticks*100:UINT64_MAX;
    try{waiters.push_back({0,pending,handles.data(),count,any,pcr});}
    catch(const std::bad_alloc&){return no_memory;}
    const auto waiter=std::prev(waiters.end());
    try{
        while(waiter->status==pending){
            const T next=refreshTimers();
            if(waiter->status!=pending)break;
            const T elapsed=nowNs()-start;
            if(elapsed>=budget){waiter->status=timeout;break;}
            if(parallelGuest){
                if(parallelCheck)parallelCheck();
                if(!gate.wait(lock,std::min({next,budget-elapsed,parallelSlice}))){waiter->status=failed;break;}
            }else if(workerHooks.waitHandle){
                lock.unlock();
                try{workerHooks.waitHandle(ctx.r13.u32,&waiter->status,budget-elapsed);}
                catch(...){lock.lock();throw;}
                lock.lock();
            }else if(!gate.wait(lock,std::min(next,budget-elapsed))){waiter->status=failed;break;}
        }
    }catch(...){waiters.erase(waiter);throw;}
    const U result=waiter->status;
    waiters.erase(waiter);
    return result;
}
