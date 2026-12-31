/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2020-2022,2024 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

package com.refinitiv.eta.valueadd.reactor;

import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.LinkedList;

import com.refinitiv.eta.codec.Buffer;
import com.refinitiv.eta.valueadd.common.VaNode;
import com.refinitiv.eta.valueadd.domainrep.rdm.directory.DirectoryMsgFactory;
import com.refinitiv.eta.valueadd.domainrep.rdm.directory.Service;
import com.refinitiv.eta.valueadd.reactor.WlRequest.State;

/* Watchlist service that contains necessary information regarding the service. */
class WlService extends VaNode
{
    Service _rdmService = DirectoryMsgFactory.createService();
    long _numOutstandingRequests; // number of outstanding requests for service
    
    /* waiting request list to handle cases where request could not be submitted with
     * directory stream up but the open window wasn't open */
    LinkedHashSet<WlRequest> _waitingRequestList = new LinkedHashSet<WlRequest>();
    
    /* watchlist streams associated with this service */
    LinkedHashSet<WlStream> _streamList = new LinkedHashSet<WlStream>(); 
    
    /* Table of item groups, by ID.  */
    HashMap<Buffer, WlItemGroup> _itemGroupTable = new HashMap<Buffer, WlItemGroup>();
    
    /* Linked list of item groups that are contained in itemGroupTable */
    LinkedList<Buffer> _itemGroupList = new LinkedList<Buffer>();
    
    WlInteger _tableKey;
    
    /* Returns the RDM service. Use to get or set RDM service. */
    Service rdmService()
    {
        return _rdmService;
    }

    /* Returns the number of outstanding requests. */
    long numOutstandingRequests()
    {
        return _numOutstandingRequests;
    }

    /* Counts the request of a stream as outstanding, until requestDone() is called for the stream. */
    void requestSent(WlStream wlStream)
    {
        if (!wlStream._isRequestOutstanding)
        {
            wlStream._isRequestOutstanding = true;
            _numOutstandingRequests++;
        }
    }

    /* The request of a stream is not outstanding anymore. Does nothing if it was not counted. */
    void requestDone(WlStream wlStream)
    {
        if (wlStream._isRequestOutstanding)
        {
            wlStream._isRequestOutstanding = false;
            _numOutstandingRequests--;
        }
    }
    
    /* Returns the waiting request list. Handle cases where request could not be
     * submitted with directory stream up but the open window wasn't open. */
    LinkedHashSet<WlRequest> waitingRequestList()
    {
        return _waitingRequestList;
    }
    
    /* Returns the list of streams associated with this service. */
    LinkedHashSet<WlStream> streamList()
    {
        return _streamList;
    }
    
    /*
     * Adds a wlItemGroup into wlItemGroupTable with the key provided.
     */
    void itemGroupTablePut(Buffer key, WlItemGroup wlItemGroup)
    {
    	_itemGroupList.add(key);
    	_itemGroupTable.put(key, wlItemGroup);
    }
    
    /*
     * Returns a wlItemGroup fomr the itemGroupTable based on the key.
     */
    WlItemGroup itemGroupTableGet(Buffer key)
    {
    	return _itemGroupTable.get(key);
    }
    
    /*
     * 	Removes a wlItemGroup from the itemGroupTable based on the key
     * 	and returns the previous value associated with key, or null if there was no mapping for key.
     */
    WlItemGroup itemGroupTableRemove(Buffer key)
    {
    	_itemGroupList.remove(key);
    	return _itemGroupTable.remove(key);
    }
    
    void tableKey(WlInteger tableKey)
    {
        _tableKey = tableKey;
    }
    
    WlInteger tableKey()
    {
        return _tableKey;
    }

    /* Clears the object for re-use. */
    void clear()
    {
        _numOutstandingRequests = 0;
        
        _waitingRequestList.clear();

        /*  Clear stream list (don't repool streams; item handler will already do that) */
        _streamList.clear();
        
        _itemGroupTable.clear();
        _itemGroupList.clear();
        _tableKey = null;
    }
    
    @Override
    public void returnToPool()
    {
    	 WlRequest wlRequest = null;
         while ((wlRequest = WlRequest.pollFirst(_waitingRequestList)) != null)
         {
         	wlRequest.state(State.RETURN_TO_POOL);
                wlRequest.returnToPool();
         }
         
         for (int i = 0; i < _itemGroupList.size(); ++i)
         {
         	_itemGroupTable.get(_itemGroupList.get(i)).returnToPool();
         }

         _itemGroupTable.clear();
         _itemGroupList.clear();
    	
    	super.returnToPool();
    }
}
